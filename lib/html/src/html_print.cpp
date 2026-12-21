// HTML print jobs: a document loaded afresh for print, and written once it has loaded.

#include "pr/html_print.h"

#include "pr/alloc.h"
#include "pr/dom.h"
#include "pr/draw_play.h"
#include "pr/draw_renderer.h"
#include "pr/layout_compositor.h"
#include "pr/layout_scene.h"
#include "pr/texture_cache.h"

#include "html/src/html_page.h"
#include "html/src/html_window.h"

namespace pr_impl {

struct HtmlPrintJob {
    PrHtmlPrintJob* handle;             // the job, as its ready function is given it
    PrHtmlPage* page;
    PrLayoutCompositor* compositor;     // takes the scenes of the view, which nothing shows
    PrHtmlView* view;
    PrDomAgent* agent;
    PrTextureCache* textures;           // the host's cache, whose arrivals may complete the pages' images
    PrHtmlPrintJobReadyFn ready;
    void* PR_NULLABLE readyContext;

    // What the last check of the pages saw, if `checked`: the cache's arrivals and the page's fetches started, before
    // it painted the pages. The pages are painted again only once either has changed, since nothing else completes
    // their images.
    uint64_t checkedArrivals;
    uint64_t checkedFetches;
    bool checked;

    bool posted;                        // the task that tells the host is posted, so the job is ready
    bool destroyed;                     // the job was destroyed before that task ran, which frees it
};

namespace {

// Returns true if every page of the job's document, laid out for the paper as it now is, draws each of its images
// whole. A painted page asks the cache for what it lacks.
bool pagesComplete(HtmlPrintJob* job) {
    uint32_t count = prHtmlViewPageCount(job->view);
    // The print's own styles may name images that the screen's did not, which the page count starts fetching.
    if (prHtmlPageIsFetching(job->page))
        return false;
    PrLayoutPlayer* player = prLayoutPlayerCreate();
    bool complete = true;
    for (uint32_t i = 0; i < count && complete; ++i) {
        PrDrawPlay play = prHtmlViewPaintPage(job->view, i, player);
        const PrDrawPicture* picture = prDrawPlayPicture(&play);
        complete = picture == nullptr || prDrawPictureAwaitedCount(picture) == 0;
        prDrawPictureRelease(picture);
    }
    prLayoutPlayerDestroy(player);
    return complete;
}

void freeJob(HtmlPrintJob* job) {
    prMemoryFree(job);
}

// Tells the host that the job is ready, in a task of the agent, where the host may destroy the job.
void runReady(void* PR_NULLABLE context) {
    HtmlPrintJob* job = static_cast<HtmlPrintJob*>(context);
    job->posted = false;
    if (job->destroyed) {
        freeJob(job);
        return;
    }
    PrStatus status = job->page->window->errorDocument ? PrStatus_Io : PrStatus_Ok;
    job->ready(job->readyContext, job->handle, status);
}

// Checks, after each run of the agent's tasks, whether the job's document has loaded with every image of its pages.
void update(void* PR_NULLABLE context) {
    HtmlPrintJob* job = static_cast<HtmlPrintJob*>(context);
    PrHtmlPage* page = job->page;
    if (job->posted || prHtmlPageIsNavigating(page) || !page->loaded || !page->completelyLoaded ||
            prHtmlPageIsFetching(page))
        return;
    uint64_t arrivals = prTextureCacheArrivals(job->textures);
    uint64_t fetches = prHtmlPageFetchesStarted(page);
    if (job->checked && arrivals == job->checkedArrivals && fetches == job->checkedFetches)
        return;
    job->checked = true;
    job->checkedArrivals = arrivals;
    job->checkedFetches = fetches;
    if (!pagesComplete(job))
        return;
    job->posted = true;
    prDomAgentPost(job->agent, runReady, job);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrHtmlPrintJob : HtmlPrintJob {};

PrStatus prHtmlPrintJobCreate(const PrHtmlPrintJobDesc* desc, PrHtmlPrintJob* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    const PrHtmlHost& host = *desc->host;
    if (host.renderer == nullptr || !prDrawRendererRendersInMemory(host.renderer) || host.textures == nullptr)
        return PrStatus_NotAllowed;
    PrHtmlPrintJob* job = allocZeroed<PrHtmlPrintJob>();
    job->handle = job;
    job->textures = host.textures;
    job->ready = desc->ready;
    job->readyContext = desc->readyContext;
    job->page = prHtmlPageCreate(&host);
    job->agent = prHtmlPageAgent(job->page);
    if (desc->languages.data != nullptr)
        prHtmlPageSetLanguages(job->page, desc->languages);
    // The viewport is the paper's, which a paged view's media queries see in any case.
    prHtmlPageSetViewport(job->page, prLayoutVecToPx(desc->paper.extent));
    PrLayoutCompositorDesc compositor{.clock = prHtmlPageClock(job->page)};
    job->compositor = prLayoutCompositorCreate(&compositor);
    PrHtmlViewDesc view{.page = job->page, .compositor = job->compositor};
    job->view = prHtmlViewCreate(&view);
    if (desc->display != nullptr)
        prHtmlViewSetDisplay(job->view, desc->display);
    if (desc->preferences != nullptr)
        prHtmlViewSetUserPreferences(job->view, desc->preferences);
    prHtmlViewSetPaged(job->view, &desc->paper, 0);
    PrStatus status = prHtmlPageNavigate(job->page, desc->url);
    if (status != PrStatus_Ok) {
        prHtmlViewDestroy(job->view);
        prLayoutCompositorDestroy(job->compositor);
        prHtmlPageDestroy(job->page);
        freeJob(job);
        return status;
    }
    prDomAgentAddUpdate(job->agent, update, static_cast<HtmlPrintJob*>(job));
    *out = job;
    return PrStatus_Ok;
}

void prHtmlPrintJobDestroy(PrHtmlPrintJob* PR_NULLABLE job) {
    if (job == nullptr)
        return;
    prDomAgentRemoveUpdate(job->agent, update, static_cast<HtmlPrintJob*>(job));
    prHtmlViewDestroy(job->view);
    prLayoutCompositorDestroy(job->compositor);
    prHtmlPageDestroy(job->page);
    // A task that tells the host has been posted, and frees the job once it runs.
    if (job->posted)
        job->destroyed = true;
    else
        freeJob(job);
}

PrHtmlPage* prHtmlPrintJobPage(PrHtmlPrintJob* job) {
    return job->page;
}

bool prHtmlPrintJobWrite(PrHtmlPrintJob* job, PrDrawWriter* writer, PrDrawWriterWriteFn write, void* PR_NULLABLE context) {
    return prHtmlViewWriteDocument(job->view, writer, write, context);
}
