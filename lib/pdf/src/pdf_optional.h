// Optional content (ISO 32000-2, 8.11): whether content that an optional content group or membership dictionary marks
// is visible, which the interpreter asks of marked content and XObjects, and the annotations of pr/pdf_annotation.h of
// themselves.
//
// A group's state is the default configuration's (8.11.4.3): its BaseState, unless its OFF or ON array lists the group.
// Then the configuration's usage application dictionaries (AS) of the event of the intent, View or Print, adjust the
// groups that they list by the categories that they name of each group's usage (8.11.4.4): View by ViewState, Print by
// PrintState, and Zoom by whether the zoom is within min and max. A group whose usage gives a state for none of the
// categories keeps its state, and one that some category recommends OFF is off. Export, User and Language recommend
// nothing to a viewer. A document without optional content properties shows all of its content.

#pragma once

#include "pr/base.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Whom optional content shows to: the document, the intent and the zoom.
struct PdfOptionalContent {
    const PrPdfDocument* document;
    PrPdfIntent intent;
    float zoom;
};

// Returns true if content marked by `value`, an optional content group or membership dictionary (8.11.2), resolved or
// not, is visible. Anything else does not hide content.
bool pdfOptionalContentVisible(const PdfOptionalContent& oc, const PrPdfValue& value);

// Returns true if the OC entry of `dictionary`, an XObject's or an annotation's (8.11.3.3), lets it show: it has none,
// or what it names is visible.
bool pdfOptionalContentShows(const PdfOptionalContent& oc, const PrPdfValue& dictionary);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
