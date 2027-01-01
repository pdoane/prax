// HTML print jobs: a document loaded afresh for print, and written once it has loaded.
//
// A print job prints a document as a new load of its URL makes it, in a top-level browsing context of its own, laid out
// for print from the start (prHtmlViewSetPaged). Nothing of a page that shows the document carries over: not its scroll
// offsets, its form controls' values, nor what its scripts changed. The job's page runs on its host's agent, as any
// page does, so the job never blocks: after each run of the agent's tasks (prDomAgentRun), the job checks whether it is
// ready, and it tells its host once its document has loaded, with every image that its pages draw.
//
// The job's host presents the document with a renderer that renders in memory (prDrawRendererRendersInMemory), whose
// texture cache is on that renderer's device, since the writer that the document is written by rasterizes with that
// renderer and reads the pages' textures in place (PrDrawWriterOptions::rasterizer). A host whose pages are shown by a
// renderer on a GPU prints through a renderer of its own in memory.

#pragma once

#include "pr/app_display.h"
#include "pr/app_user_preferences.h"
#include "pr/base.h"
#include "pr/charset.h"
#include "pr/draw_writer.h"
#include "pr/html_page.h"
#include "pr/html_view.h"
#include "pr/layout_page.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A document loaded afresh for print.
typedef struct PrHtmlPrintJob PrHtmlPrintJob;

// Called once the job is ready to write (prHtmlPrintJobWrite), in a task of the job's agent, with Ok, or with Io if the
// document did not load and its page shows why instead. The host may write and destroy the job during the call.
typedef void (*PrHtmlPrintJobReadyFn)(void* PR_NULLABLE context, PrHtmlPrintJob* job, PrStatus status);

// Parameters for creating a print job.
typedef struct PrHtmlPrintJobDesc {
    // The host of the job's page, as prHtmlPageCreate takes it. Its renderer renders in memory, and its texture cache
    // is on the renderer's device. The cache's arrivals wake the page's agent (prDomAgentWake), so that the job sees
    // the images that arrive after the document's load.
    const PrHtmlHost* host;

    // The absolute URL of the document, which the job's page navigates to as a user's navigation does
    // (prHtmlPageNavigate): with no origin and no referrer, as a reload of the document fetches it.
    PrStringView url;

    // The page box before any @page rule applies, as a printer's paper and margins give it.
    PrLayoutPageBox paper;

    // The display that the document is laid out for, and the user's preferences, or null for the defaults.
    const PrAppDisplay* PR_NULLABLE display;
    const PrAppUserPreferences* PR_NULLABLE preferences;

    // The user's preferred languages, as prHtmlPageSetLanguages takes them, or the null view for the page's default.
    PrStringView languages;

    // The charset of a document that names none, as prHtmlPageSetDefaultCharset takes it, or PrCharset_None for the
    // page's default. A host that prints what a page shows gives the page's own.
    PrCharset defaultCharset;

    PrHtmlPrintJobReadyFn ready;
    void* PR_NULLABLE readyContext;
} PrHtmlPrintJobDesc;

// Creates a print job, and starts the navigation of its page. The job is ready once its page's navigation has ended,
// its document has completely loaded (html/#completely-loaded) and fetches nothing, and its pages, as they are laid out
// for the paper, draw every image whole. Returns NotAllowed if the host's renderer does not render in memory or the
// host has no texture cache, and the status of prHtmlPageNavigate if the navigation does not start. On failure, `*out`
// is null. Call on the thread of the host's agent, outside the scripts of its pages. A load that never ends never makes
// the job ready, and the host that gives up on it destroys it.
PrStatus prHtmlPrintJobCreate(const PrHtmlPrintJobDesc* desc, PrHtmlPrintJob* PR_NULLABLE* PR_NONNULL out);

// Destroys the job, its page and what presents the page. A job that is not ready is cancelled, and its ready function
// is never called. Call on the thread of the job's agent.
void prHtmlPrintJobDestroy(PrHtmlPrintJob* PR_NULLABLE job);

// Returns the job's page.
PrHtmlPage* prHtmlPrintJobPage(PrHtmlPrintJob* job);

// Writes the job's document by `writer` (pr/draw_writer.h), whose outputs go to `write` with `context`, as
// prHtmlViewWriteDocument writes a paged view's: each page on its sheet, marked and tagged with the document's
// structure. The writer rasterizes with the job's renderer (PrDrawWriterOptions::rasterizer). Its phases are
// prHtmlViewWriteDocument's scopes. Returns false, writing nothing, while the document is render-blocked.
bool prHtmlPrintJobWrite(PrHtmlPrintJob* job, PrDrawWriter* writer, PrDrawWriterWriteFn write, void* PR_NULLABLE context);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
