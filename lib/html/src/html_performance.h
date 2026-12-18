// The performance timeline's implementation, and how a page reports its fetches and its document's load to it.

#pragma once

#include "pr/html_performance.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A metric of a Server-Timing header (server-timing/#the-performanceservertiming-interface).
struct HtmlServerMetric {
    PrRawString name;
    PrRawString description;
    double duration;
};

// An entry of a timeline.
struct HtmlPerformanceEntry {
    uint32_t references;
    uint32_t sequence;              // the order of creation, which orders entries with the same start time
    PrHtmlPerformanceEntryType type;
    PrHtmlNavigationType navigationType;
    uint32_t redirectCount;
    PrRawString name;
    PrRawString detail;
    double startTime;
    double duration;

    // The moments of a navigation or a resource, by PrHtmlPerformanceMoment.
    double moments[PrHtmlPerformanceMoment_Count];

    PrFetchInitiator initiator;
    PrFetchCacheState cacheState;
    uint16_t responseStatus;
    uint64_t transferSize;
    uint64_t encodedBodySize;
    uint64_t decodedBodySize;
    PrRawString contentType;
    PrRawString contentEncoding;
    PrStringView nextHopProtocol;
    RawArray<HtmlServerMetric> serverTiming;
};

// An immutable list of entries, as an observer receives them.
struct HtmlPerformanceEntryList {
    uint32_t references;
    RawArray<PrHtmlPerformanceEntry*> entries;     // each with a reference
};

// The entries of each type, the resource entries that wait for room, and the registered observers, each with a
// reference. Each buffer is in the order that its entries were added.
struct HtmlTimeline {
    RawArray<PrHtmlPerformanceEntry*> buffers[PrHtmlPerformanceEntryType_Count];   // by PrHtmlPerformanceEntryType
    RawArray<PrHtmlPerformanceEntry*> secondaryResources;
    RawArray<PrHtmlPerformanceObserver*> observers;
    PrHtmlPerformanceEntry* PR_NULLABLE navigation;     // the entry of the window's document, in its buffer
    uint64_t droppedResources;
    uint32_t resourceLimit;
    uint32_t sequence;              // the sequence of the last entry
    bool observerTaskQueued;
    bool bufferFullPending;
};

// A registration for entries.
struct HtmlPerformanceObserver {
    uint32_t references;
    PrHtmlPerformance* PR_NULLABLE performance;     // null once the window's timeline is reset
    PrHtmlPerformanceObserverCallback callback;
    RawArray<PrHtmlPerformanceEntry*> records;      // each with a reference
    uint32_t types;                                 // one bit for each observed PrHtmlPerformanceEntryType
    PrHtmlPerformanceObserverMode mode;
    bool requiresDropped;
};

// What a page reports of a finished fetch.
struct HtmlResourceReport {
    PrStringView url;
    PrFetchInitiator initiator;

    // The times of the fetch, on its fetcher's clock, which is the window's (PrFetchNetworkDesc::clock), and the time
    // on the window's clock at which the page asked for it. None is later than the time at which the window learns of
    // it.
    PrFetchTiming timing;
    PrClockTime requested;
    PrFetchResponseType responseType;
    uint16_t responseStatus;
    PrStringView contentType;       // the Content-Type header, or the null view for none
    PrStringView contentEncoding;   // the Content-Encoding header, or the null view for none
    PrStringView serverTiming;      // the Server-Timing headers joined by commas, or the null view for none
    PrStringView sentReferrer;      // the referrer that the request sent, or the null view for none

    // The network error that the fetch ended in, or None. Its entry shows what a network error's response does: no
    // status, headers or body, and only the start and end of the fetch.
    PrNetError error;
};

// Adds an entry for a fetch to the window's timeline (resource-timing/#dfn-mark-resource-timing), which a fetch that
// ended in a network error has too (fetch/#fetch-finale). A fetch that does not use HTTP has no entry.
void htmlPerformanceMarkResource(PrHtmlWindow* window, const HtmlResourceReport* report);

// Adds the entry of the navigation of the window's document at `url` to the timeline, without passing it to observers
// (navigation-timing-2/#create-the-navigation-timing-entry). The window's time origin is the navigation's start. A null
// `report` stands for a document that no fetch of the page fetched, whose fetch's moments are now.
void htmlPerformanceBeginNavigation(PrHtmlWindow* window, PrStringView url, const HtmlResourceReport* PR_NULLABLE report,
    PrHtmlNavigationType type);

// Updates the navigation's entry with the measurements of its finished fetch.
void htmlPerformanceEndNavigationFetch(PrHtmlWindow* window, const HtmlResourceReport* report);

// Records a moment of the document's load at the window's current time. A moment keeps its first value, as
// document.open() would otherwise change it (navigation-timing-2/#dom-performancetiming-domcomplete).
void htmlPerformanceLoadMoment(PrHtmlWindow* window, PrHtmlPerformanceMoment moment);

// Passes the navigation's entry to the observers, once its document has loaded
// (navigation-timing-2/#queue-the-navigation-timing-entry).
void htmlPerformanceQueueNavigation(PrHtmlWindow* window);

// Unregisters the observers and frees the timeline of a window that is closing.
void htmlPerformanceReset(PrHtmlPerformance* performance);

} // namespace pr_impl

// C opaque types
struct PrHtmlPerformanceEntry : pr_impl::HtmlPerformanceEntry {};
struct PrHtmlPerformanceEntryList : pr_impl::HtmlPerformanceEntryList {};
struct PrHtmlPerformanceObserver : pr_impl::HtmlPerformanceObserver {};

PR_ASSUME_NONNULL_END
