// Web views: the interface's contract around each backend's functions.

#include "pr/webview.h"

#include "pr/assert.h"
#include "pr/webview_backend.h"

void prWebViewDestroy(PrWebView* PR_NULLABLE view) {
    if (view != nullptr)
        view->destroyFn(view);
}

void prWebViewResize(PrWebView* view, PrUVec2 viewport) {
    view->resizeFn(view, viewport);
}

void prWebViewLoad(PrWebView* view, PrStringView url, PrWebViewDoneFn done, void* PR_NULLABLE context) {
    view->loadFn(view, url, done, context);
}

void prWebViewEvaluate(PrWebView* view, PrStringView script, PrWebViewResultFn done, void* PR_NULLABLE context) {
    view->evaluateFn(view, script, done, context);
}

void prWebViewCapture(PrWebView* view, PrRect rect, PrUVec2 size, PrWebViewCaptureFn done, void* PR_NULLABLE context) {
    view->captureFn(view, rect, size, done, context);
}

void prWebViewShow(PrWebView* view, const PrSurface* host, PrRect clip, PrRect frame) {
    view->showFn(view, host, clip, frame);
}

void prWebViewHide(PrWebView* view) {
    view->hideFn(view);
}

PrStatus prWebViewPrint(PrWebView* view, PrStringView path, PrVec2 paper, PrWebViewDoneFn done, void* PR_NULLABLE context) {
    if (view->printFn == nullptr)
        return PrStatus_NotSupported;
    view->printFn(view, path, paper, done, context);
    return PrStatus_Ok;
}

PrStatus prWebViewSendInput(PrWebView* view, const PrAppEvent* events, uint32_t count, PrWebViewDoneFn done,
        void* PR_NULLABLE context) {
    if (view->sendInputFn == nullptr)
        return PrStatus_NotSupported;
    return view->sendInputFn(view, events, count, done, context);
}

uint32_t prWebViewProcesses(PrWebView* view, PrWebViewProcess* PR_NULLABLE out, uint32_t capacity) {
    return view->processesFn != nullptr ? view->processesFn(view, out, capacity) : 0;
}
