// What the chrome and the window show of a tab's page, which the page's thread publishes, and when a publication
// changes it.

#pragma once

#include "pr/app_window.h"
#include "pr/base.h"
#include "pr/html_pdf.h"
#include "pr/string.h"

PR_ASSUME_NONNULL_BEGIN

namespace browser {

using namespace pr;

// Holds one reference to a PDF that a tab's viewer shows (pr/html_pdf.h), or none, which keeps the PDF while the chrome
// shows it, on any thread, even once the tab's document no longer shows it. Copying takes another reference, and moving
// passes the reference on.
struct PdfRef {
    PdfRef() = default;
    explicit PdfRef(PrHtmlPdf* PR_NULLABLE held) : pdf(held) {
        if (pdf != nullptr)
            prHtmlPdfRetain(pdf);
    }
    PdfRef(const PdfRef& other) : PdfRef(other.pdf) {}
    PdfRef(PdfRef&& other) : pdf(other.pdf) { other.pdf = nullptr; }

    PdfRef& operator=(PdfRef other) {
        PrHtmlPdf* PR_NULLABLE held = pdf;
        pdf = other.pdf;
        other.pdf = held;
        return *this;
    }

    ~PdfRef() { prHtmlPdfRelease(pdf); }

    // The PDF, or null if there is none.
    PrHtmlPdf* PR_NULLABLE get() const { return pdf; }
    explicit operator bool() const { return pdf != nullptr; }
    friend bool operator==(const PdfRef& a, const PdfRef& b) { return a.pdf == b.pdf; }

    // The PDF's document. There must be a PDF.
    const PrPdfDocument* document() const { return prHtmlPdfDocument(pdf); }

private:
    PrHtmlPdf* PR_NULLABLE pdf = nullptr;
};

// What the chrome shows of a tab's page.
struct TabInfo {
    String url;                // the URL of the page's document
    String title;              // the document's title, or empty if it has none
    String iconUrl;            // the URL of the icon of the last document that loaded, or empty if it has none
    bool loading = false;      // true while the page fetches its document or the resources that it needs
    bool canGoBack = false;    // true if the session history has entries before the current one
    bool canGoForward = false; // true if the session history has entries after the current one

    // The PDF that the page's document shows, if it is a PDF viewer's (prHtmlWindowPdfViewer), and the index of its
    // page most in view.
    PdfRef pdf;
    uint32_t pdfPage = 0;

    // What the document reports to the window (prHtmlViewOutput), in the page's px.
    PrAppOutput output{};
};

// Returns true if two publications of a tab show the same document in the same state.
bool tabInfoShowsSameDocument(const TabInfo& a, const TabInfo& b);

// Returns true if publication `b` of a tab changes nothing that the chrome or the window does with publication `a`.
// That is so if `b` shows the same document in the same state, the same PDF at the same page if it shows one, and its
// document reports the same output to the window, including whether the document wants a frame. A publication that
// differs must reach the window, or the window keeps acting on an output that the document no longer reports.
bool tabInfoIsSame(const TabInfo& a, const TabInfo& b);

} // namespace browser

PR_ASSUME_NONNULL_END
