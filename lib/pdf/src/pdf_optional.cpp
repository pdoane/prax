// Optional content (pdf/src/pdf_optional.h).

#include "pdf/src/pdf_optional.h"

#include "pdf/src/pdf_document.h"

namespace pr_impl {

namespace {

// The deepest nesting of a visibility expression that is evaluated.
constexpr uint32_t kMaxExpressionDepth = 32;

// What a category of a group's usage recommends for its state.
enum {
    Recommendation_None,
    Recommendation_On,
    Recommendation_Off,
};
typedef uint8_t Recommendation;

// Returns true if `a` and `b` are the same dictionary of the file.
bool sameObject(const PrPdfValue& a, const PrPdfValue& b) {
    return a.kind == PrPdfKind_Dictionary && b.kind == PrPdfKind_Dictionary && a.entries == b.entries;
}

// Returns true if the array `array` lists the dictionary `group`.
bool lists(PrPdfFile* file, const PrPdfValue& array, const PrPdfValue& group) {
    for (uint32_t i = 0; array.kind == PrPdfKind_Array && i < array.count; ++i) {
        if (sameObject(pdfDocumentItem(file, array, i), group))
            return true;
    }
    return false;
}

// Returns what the state named by `key` of the dictionary `entry` of a usage recommends: ON or OFF, or nothing.
Recommendation stateOf(PrPdfFile* file, const PrPdfValue& entry, PrStringView key) {
    PrPdfValue state = pdfDocumentGet(file, entry, key);
    if (prPdfValueIsName(&state, "ON"))
        return Recommendation_On;
    if (prPdfValueIsName(&state, "OFF"))
        return Recommendation_Off;
    return Recommendation_None;
}

// Returns what the category `category` of the usage dictionary `usage` recommends for its group (8.11.4.4).
Recommendation recommend(const PdfOptionalContent& oc, const PrPdfValue& usage, const PrPdfValue& category) {
    PrPdfFile* file = prPdfDocumentFile(oc.document);
    if (prPdfValueIsName(&category, "View"))
        return stateOf(file, pdfDocumentGet(file, usage, "View"), "ViewState");
    if (prPdfValueIsName(&category, "Print"))
        return stateOf(file, pdfDocumentGet(file, usage, "Print"), "PrintState");
    if (prPdfValueIsName(&category, "Zoom")) {
        PrPdfValue zoom = pdfDocumentGet(file, usage, "Zoom");
        if (zoom.kind != PrPdfKind_Dictionary)
            return Recommendation_None;
        double min = 0;
        double max = 0;
        pdfDocumentNumber(file, pdfDocumentGet(file, zoom, "min"), &min);
        bool bounded = pdfDocumentNumber(file, pdfDocumentGet(file, zoom, "max"), &max);
        return double(oc.zoom) >= min && (!bounded || double(oc.zoom) < max) ? Recommendation_On : Recommendation_Off;
    }
    return Recommendation_None;
}

// Returns true if the optional content group `group` is on: its state in the default configuration (8.11.4.3), as the
// usage application dictionaries of the intent's event adjust it (8.11.4.4).
bool groupOn(const PdfOptionalContent& oc, const PrPdfValue& group) {
    PrPdfFile* file = prPdfDocumentFile(oc.document);
    PrPdfValue properties = pdfDocumentGet(file, prPdfDocumentCatalog(oc.document), "OCProperties");
    PrPdfValue config = pdfDocumentGet(file, properties, "D");
    PrPdfValue base = pdfDocumentGet(file, config, "BaseState");
    bool on = !prPdfValueIsName(&base, "OFF");
    if (lists(file, pdfDocumentGet(file, config, "OFF"), group))
        on = false;
    else if (lists(file, pdfDocumentGet(file, config, "ON"), group))
        on = true;
    PrPdfValue applications = pdfDocumentGet(file, config, "AS");
    if (applications.kind != PrPdfKind_Array)
        return on;
    PrStringView event = "View";
    if (oc.intent == PrPdfIntent_Print)
        event = "Print";
    PrPdfValue usage = pdfDocumentGet(file, group, "Usage");
    bool managed = false;
    bool allOn = true;
    for (uint32_t i = 0; i < applications.count; ++i) {
        PrPdfValue application = pdfDocumentItem(file, applications, i);
        PrPdfValue applied = pdfDocumentGet(file, application, "Event");
        if (!prPdfValueIsName(&applied, event) || !lists(file, pdfDocumentGet(file, application, "OCGs"), group))
            continue;
        PrPdfValue categories = pdfDocumentGet(file, application, "Category");
        for (uint32_t j = 0; categories.kind == PrPdfKind_Array && j < categories.count; ++j) {
            Recommendation recommendation = recommend(oc, usage, pdfDocumentItem(file, categories, j));
            if (recommendation == Recommendation_None)
                continue;
            managed = true;
            allOn = allOn && recommendation == Recommendation_On;
        }
    }
    return managed ? allOn : on;
}

// Returns true if a visibility expression (8.11.2.2, Table 99) is true, to a nesting of kMaxExpressionDepth.
bool expressionTrue(const PdfOptionalContent& oc, const PrPdfValue& expression, uint32_t depth) {
    PrPdfFile* file = prPdfDocumentFile(oc.document);
    if (expression.kind == PrPdfKind_Dictionary)
        return groupOn(oc, expression);
    if (expression.kind != PrPdfKind_Array || expression.count == 0 || depth >= kMaxExpressionDepth)
        return true;
    PrPdfValue op = pdfDocumentItem(file, expression, 0);
    if (prPdfValueIsName(&op, "Not"))
        return expression.count < 2 || !expressionTrue(oc, pdfDocumentItem(file, expression, 1), depth + 1);
    bool all = prPdfValueIsName(&op, "And");
    for (uint32_t i = 1; i < expression.count; ++i) {
        bool value = expressionTrue(oc, pdfDocumentItem(file, expression, i), depth + 1);
        if (value != all)
            return value;
    }
    return all;
}

} // namespace

bool pdfOptionalContentVisible(const PdfOptionalContent& oc, const PrPdfValue& value) {
    PrPdfFile* file = prPdfDocumentFile(oc.document);
    PrPdfValue resolved = prPdfFileResolve(file, &value);
    PrPdfValue type = pdfDocumentGet(file, resolved, "Type");
    if (prPdfValueIsName(&type, "OCG"))
        return groupOn(oc, resolved);
    if (!prPdfValueIsName(&type, "OCMD"))
        return true;
    PrPdfValue expression = pdfDocumentGet(file, resolved, "VE");
    if (expression.kind == PrPdfKind_Array)
        return expressionTrue(oc, expression, 0);
    // A policy over the groups, AnyOn by default, of which nulls are ignored.
    PrPdfValue groups = pdfDocumentGet(file, resolved, "OCGs");
    if (groups.kind == PrPdfKind_Dictionary)
        groups = prPdfValueFromArray(&groups, 1);
    if (groups.kind != PrPdfKind_Array)
        return true;
    PrPdfValue policy = pdfDocumentGet(file, resolved, "P");
    bool wantOn = !prPdfValueIsName(&policy, "AnyOff") && !prPdfValueIsName(&policy, "AllOff");
    bool all = prPdfValueIsName(&policy, "AllOn") || prPdfValueIsName(&policy, "AllOff");
    uint32_t counted = 0;
    uint32_t matching = 0;
    for (uint32_t i = 0; i < groups.count; ++i) {
        PrPdfValue group = pdfDocumentItem(file, groups, i);
        if (group.kind != PrPdfKind_Dictionary)
            continue;
        ++counted;
        if (groupOn(oc, group) == wantOn)
            ++matching;
    }
    if (counted == 0)
        return true;
    return all ? matching == counted : matching != 0;
}

bool pdfOptionalContentShows(const PdfOptionalContent& oc, const PrPdfValue& dictionary) {
    PrPdfValue entry = pdfDocumentGet(prPdfDocumentFile(oc.document), dictionary, "OC");
    return entry.kind == PrPdfKind_Null || pdfOptionalContentVisible(oc, entry);
}

} // namespace pr_impl
