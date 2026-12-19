// The annotations of a document's pages (pr/pdf_annotation.h, pdf/src/pdf_annotation.h).

#include "pr/pdf_annotation.h"
#include "pdf/src/pdf_annotation.h"

#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/mem.h"
#include "pr/raw_string.h"

#include "pdf/src/pdf_appearance.h"
#include "pdf/src/pdf_document.h"
#include "pdf/src/pdf_optional.h"

namespace pr_impl {

namespace {

// The subtypes of the annotation types, by type.
constexpr PrStringView kTypeNames[] = {
    {}, "Text", "Link", "FreeText", "Line", "Square", "Circle", "Polygon", "PolyLine", "Highlight", "Underline",
    "Squiggly", "StrikeOut", "Caret", "Stamp", "Ink", "Popup", "FileAttachment", "Sound", "Movie", "Screen", "Widget",
    "PrinterMark", "TrapNet", "Watermark", "3D", "Redact", "Projection", "RichMedia",
};
static_assert(countOf(kTypeNames) == PrPdfAnnotationType_Count);

// The types of action, by their S, in the order of PrPdfActionType from GoTo.
constexpr PrStringView kActionNames[] = {
    "GoTo", "GoToR", "GoToE", "GoToDp", "Launch", "Thread", "URI", "Sound", "Movie", "Hide", "Named", "SubmitForm",
    "ResetForm", "ImportData", "SetOCGState", "Rendition", "Trans", "GoTo3DView", "JavaScript", "RichMediaExecute",
};
static_assert(countOf(kActionNames) == PrPdfActionType_Unknown - PrPdfActionType_GoTo);

// The deepest that a walk up a field's parents goes, which a loop of parents runs out of.
constexpr uint32_t kMaxFieldDepth = 32;

// What reading a page's annotations writes into: the document's arena, which keeps their strings.
struct Reader {
    const PrPdfDocument* document;
    PrPdfFile* file;
    Arena& arena;
    PrRawString decoded;
};

// Returns a copy of `text` that the document keeps.
PrStringView keep(Reader& r, PrStringView text) {
    if (text.size == 0)
        return PrStringView{};
    char* copy = r.arena.alloc<char>(uint32_t(text.size));
    prMemCopy(copy, text.data, text.size);
    return PrStringView{copy, text.size};
}

// Returns the text string `value` as UTF-8 that the document keeps, or empty if it is no string.
PrStringView keepText(Reader& r, const PrPdfValue& value) {
    if (value.kind != PrPdfKind_String)
        return PrStringView{};
    prRawStringClear(&r.decoded);
    return keep(r, prPdfTextDecode(prPdfValueString(&value), &r.decoded));
}

PrStringView bytesOf(const PrPdfValue& value) {
    PrByteView bytes = prPdfValueString(&value);
    return PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size};
}

PrPdfAnnotationType typeOf(const PrPdfValue& subtype) {
    for (uint32_t i = 1; i < countOf(kTypeNames); ++i) {
        if (prPdfValueIsName(&subtype, kTypeNames[i]))
            return PrPdfAnnotationType(i);
    }
    return PrPdfAnnotationType_Unknown;
}

// Returns the value of `key` of the field of the widget `widget`: its own, or the nearest of its parents' (12.7.4.1).
PrPdfValue inherited(PrPdfFile* file, const PrPdfValue& widget, PrStringView key) {
    PrPdfValue holder = widget;
    for (uint32_t depth = 0; depth < kMaxFieldDepth && holder.kind == PrPdfKind_Dictionary; ++depth) {
        PrPdfValue value = pdfDocumentGet(file, holder, key);
        if (value.kind != PrPdfKind_Null)
            return value;
        holder = pdfDocumentGet(file, holder, "Parent");
    }
    return prPdfValueNull();
}

// Returns the text that a choice field's option `option` shows (12.7.5.4): a text string, or the second of an array of
// its export value and the text that it shows.
PrPdfValue shownOption(PrPdfFile* file, const PrPdfValue& option) {
    if (option.kind == PrPdfKind_Array)
        return pdfDocumentItem(file, option, option.count >= 2 ? 1 : 0);
    return option;
}

// Returns the export value of a choice field's option `option`: a text string, or the first of an array.
PrPdfValue exportedOption(PrPdfFile* file, const PrPdfValue& option) {
    if (option.kind == PrPdfKind_Array)
        return pdfDocumentItem(file, option, 0);
    return option;
}

// Returns the text of the value `value` of a field, of text strings, or of names, or an array of the first of them.
PrPdfValue firstValue(PrPdfFile* file, const PrPdfValue& value) {
    if (value.kind == PrPdfKind_Array)
        return pdfDocumentItem(file, value, 0);
    return value;
}

// Reads the field that the widget `widget` shows (12.7.4).
PrPdfField fieldOf(Reader& r, const PrPdfValue& widget, PrPdfReference object) {
    PrPdfFile* file = r.file;
    PrPdfField out{};
    PrPdfValue type = inherited(file, widget, "FT");
    if (prPdfValueIsName(&type, "Btn"))
        out.type = PrPdfFieldType_Button;
    else if (prPdfValueIsName(&type, "Tx"))
        out.type = PrPdfFieldType_Text;
    else if (prPdfValueIsName(&type, "Ch"))
        out.type = PrPdfFieldType_Choice;
    else if (prPdfValueIsName(&type, "Sig"))
        out.type = PrPdfFieldType_Signature;
    PrPdfValue flags = inherited(file, widget, "Ff");
    if (flags.kind == PrPdfKind_Integer)
        out.flags = PrPdfFieldFlags(uint64_t(flags.integer) & 0xffffffffu);
    PrPdfValue maxLength = inherited(file, widget, "MaxLen");
    if (maxLength.kind == PrPdfKind_Integer && maxLength.integer > 0 && maxLength.integer <= int64_t(UINT32_MAX))
        out.maxLength = uint32_t(maxLength.integer);
    out.alternateName = keepText(r, inherited(file, widget, "TU"));

    // The terminal field is the nearest that has a partial name, and the name is those of it and its ancestors, from
    // the root down, joined by periods.
    PrPdfValue holder = widget;
    PrPdfReference holderObject = object;
    PrPdfValue names[kMaxFieldDepth];
    uint32_t nameCount = 0;
    out.object = PrPdfReference{};
    for (uint32_t depth = 0; depth < kMaxFieldDepth && holder.kind == PrPdfKind_Dictionary; ++depth) {
        PrPdfValue name = pdfDocumentGet(file, holder, "T");
        if (name.kind == PrPdfKind_String) {
            if (nameCount == 0)
                out.object = holderObject;
            names[nameCount++] = name;
        }
        const PrPdfValue* parent = prPdfDictionaryFind(&holder, "Parent");
        holderObject = parent != nullptr && parent->kind == PrPdfKind_Reference ? parent->reference : PrPdfReference{};
        holder = pdfDocumentGet(file, holder, "Parent");
    }
    if (nameCount == 0)
        out.object = object;
    PrRawString name = prRawStringEmpty();
    for (uint32_t i = nameCount; i-- > 0;) {
        prRawStringClear(&r.decoded);
        PrStringView part = prPdfTextDecode(prPdfValueString(&names[i]), &r.decoded);
        if (i + 1 != nameCount)
            prRawStringAppend(&name, ".");
        prRawStringAppend(&name, part);
    }
    out.name = keep(r, prRawStringView(&name));
    prRawStringReset(&name);

    PrPdfValue value = inherited(file, widget, "V");
    if (out.type == PrPdfFieldType_Text) {
        out.value = keepText(r, value);
    } else if (out.type == PrPdfFieldType_Choice) {
        // The option whose export value is the value shows its text.
        PrPdfValue selected = firstValue(file, value);
        PrPdfValue options = inherited(file, widget, "Opt");
        PrPdfValue shown = selected;
        for (uint32_t i = 0; selected.kind == PrPdfKind_String && options.kind == PrPdfKind_Array && i < options.count; ++i) {
            PrPdfValue option = pdfDocumentItem(file, options, i);
            PrPdfValue exported = exportedOption(file, option);
            if (exported.kind == PrPdfKind_String && prPdfValueEquals(&exported, &selected)) {
                shown = shownOption(file, option);
                break;
            }
        }
        out.value = keepText(r, shown);
    } else if (out.type == PrPdfFieldType_Button) {
        out.value = keep(r, prPdfValueName(&value));
        // A check box's or radio button's on state is the state of its normal appearance other than Off.
        if ((out.flags & PrPdfFieldFlag_Pushbutton) == 0) {
            PrPdfValue normal = pdfDocumentGet(file, pdfDocumentGet(file, widget, "AP"), "N");
            for (uint32_t i = 0; normal.kind == PrPdfKind_Dictionary && i < normal.count; ++i) {
                if (!(normal.entries[i].key == "Off")) {
                    out.onState = keep(r, normal.entries[i].key);
                    break;
                }
            }
            PrPdfValue state = pdfDocumentGet(file, widget, "AS");
            out.on = state.kind == PrPdfKind_Name && !prPdfValueIsName(&state, "Off");
        }
    }
    return out;
}

// Reads the annotation `annotation`, object `object` or a direct dictionary, into `out`.
void readAnnotation(Reader& r, const PrPdfValue& annotation, PrPdfReference object, PrPdfAnnotation* out) {
    PrPdfFile* file = r.file;
    *out = PrPdfAnnotation{};
    out->object = object;
    out->dictionary = annotation;
    out->type = typeOf(pdfDocumentGet(file, annotation, "Subtype"));
    PrPdfValue flags = pdfDocumentGet(file, annotation, "F");
    if (flags.kind == PrPdfKind_Integer)
        out->flags = PrPdfAnnotationFlags(uint64_t(flags.integer) & 0xffffffffu);
    pdfDocumentRect(file, pdfDocumentGet(file, annotation, "Rect"), &out->rect);
    out->contents = keepText(r, pdfDocumentGet(file, annotation, "Contents"));
    out->name = keepText(r, pdfDocumentGet(file, annotation, "NM"));
    prPdfDocumentAction(r.document, &annotation, &out->action);
    if (out->type == PrPdfAnnotationType_Widget)
        out->field = fieldOf(r, annotation, object);
}

// Returns the normal appearance of `annotation` (12.5.5): its AP's N, a stream, or the stream of the state that AS
// names in a dictionary of them; with the object of the stream. Returns false if it has no AP, or an AP without N, and
// true with a null form if its states name none.
bool ownAppearance(PrPdfFile* file, const PrPdfValue& annotation, PdfAppearance* out) {
    *out = PdfAppearance{};
    PrPdfValue appearances = pdfDocumentGet(file, annotation, "AP");
    const PrPdfValue* normal = prPdfDictionaryFind(&appearances, "N");
    if (normal == nullptr)
        return false;
    const PrPdfValue* chosen = normal;
    PrPdfValue resolved = prPdfFileResolve(file, normal);
    if (resolved.kind == PrPdfKind_Dictionary) {
        PrPdfValue state = pdfDocumentGet(file, annotation, "AS");
        chosen = state.kind == PrPdfKind_Name ? prPdfDictionaryFind(&resolved, prPdfValueName(&state)) : nullptr;
        if (chosen == nullptr)
            return true;
        resolved = prPdfFileResolve(file, chosen);
    }
    if (resolved.kind == PrPdfKind_Stream) {
        out->form = resolved;
        out->object = chosen->kind == PrPdfKind_Reference ? chosen->reference.number : kPrPdfObjectNone;
    }
    return true;
}

} // namespace

const PdfPageAnnotations& pdfDocumentAnnotations(const PdfDocument& document, uint32_t index) {
    PR_ASSERT(index < document.pages.count);
    prMutexLock(&document.annotationLock);
    if (document.annotations == nullptr) {
        document.annotations = document.annotationArena.allocZeroed<PdfPageAnnotations*>(document.pages.count);
    }
    PdfPageAnnotations* page = document.annotations[index];
    if (page == nullptr) {
        page = document.annotationArena.allocZeroed<PdfPageAnnotations>();
        Reader r{
            .document = static_cast<const PrPdfDocument*>(&document),
            .file = document.file,
            .arena = document.annotationArena,
            .decoded = prRawStringEmpty(),
        };
        PrPdfValue annots = pdfDocumentPageFind(document, index, "Annots");
        uint32_t capacity = annots.kind == PrPdfKind_Array ? annots.count : 0;
        page->annotations = document.annotationArena.alloc<PrPdfAnnotation>(capacity);
        for (uint32_t i = 0; i < capacity; ++i) {
            PrPdfValue annotation = pdfDocumentItem(document.file, annots, i);
            if (annotation.kind != PrPdfKind_Dictionary)
                continue;
            PrPdfReference object{};
            if (annots.items[i].kind == PrPdfKind_Reference)
                object = annots.items[i].reference;
            readAnnotation(r, annotation, object, &page->annotations[page->count++]);
        }
        page->appearances = document.annotationArena.allocZeroed<PdfAppearance>(page->count);
        page->found = document.annotationArena.allocZeroed<bool>(page->count);
        prRawStringReset(&r.decoded);
        document.annotations[index] = page;
    }
    prMutexUnlock(&document.annotationLock);
    return *page;
}

PdfAppearance pdfAnnotationAppearance(const PdfDocument& document, uint32_t index, uint32_t annotation,
        PrPdfDiagnostics* PR_NULLABLE diagnostics) {
    const PdfPageAnnotations& page = pdfDocumentAnnotations(document, index);
    PR_ASSERT(annotation < page.count);
    prMutexLock(&document.annotationLock);
    if (!page.found[annotation]) {
        const PrPdfAnnotation& a = page.annotations[annotation];
        PdfAppearance appearance{};
        bool own = ownAppearance(document.file, a.dictionary, &appearance);
        if (!own || pdfAppearanceReplaced(document, a)) {
            if (document.appearanceBuilder == nullptr)
                document.appearanceBuilder = prPdfBuilderCreate();
            PrPdfValue made = pdfAppearanceMake(document, a, document.appearanceBuilder,
                document.annotationArena, diagnostics);
            if (made.kind != PrPdfKind_Null || !own)
                appearance = PdfAppearance{.form = made, .object = kPrPdfObjectNone, .made = true};
        }
        page.appearances[annotation] = appearance;
        page.found[annotation] = true;
    }
    PdfAppearance out = page.appearances[annotation];
    prMutexUnlock(&document.annotationLock);
    return out;
}

void pdfDocumentAnnotationsReset(PdfDocument& document) {
    document.annotations = nullptr;
    document.annotationArena.reset();
    prPdfBuilderDestroy(document.appearanceBuilder);
    document.appearanceBuilder = nullptr;
}

} // namespace pr_impl

using namespace pr_impl;

PrStringView prPdfAnnotationTypeName(PrPdfAnnotationType type) {
    PR_ASSERT(type < PrPdfAnnotationType_Count);
    return kTypeNames[type];
}

bool prPdfDocumentAction(const PrPdfDocument* document, const PrPdfValue* holder, PrPdfAction* out) {
    PrPdfFile* file = prPdfDocumentFile(document);
    *out = PrPdfAction{};
    PrPdfValue nothing = prPdfValueNull();
    prPdfDocumentDestination(document, &nothing, &out->destination);
    PrPdfValue dest = pdfDocumentGet(file, *holder, "Dest");
    PrPdfValue action = pdfDocumentGet(file, *holder, "A");
    if (dest.kind != PrPdfKind_Null) {
        out->type = PrPdfActionType_GoTo;
        prPdfDocumentDestination(document, &dest, &out->destination);
        return true;
    }
    if (action.kind != PrPdfKind_Dictionary)
        return false;
    PrPdfValue type = pdfDocumentGet(file, action, "S");
    out->type = PrPdfActionType_Unknown;
    for (uint32_t i = 0; i < countOf(kActionNames); ++i) {
        if (prPdfValueIsName(&type, kActionNames[i]))
            out->type = PrPdfActionType(PrPdfActionType_GoTo + i);
    }
    if (out->type == PrPdfActionType_GoTo) {
        PrPdfValue to = pdfDocumentGet(file, action, "D");
        prPdfDocumentDestination(document, &to, &out->destination);
    } else if (out->type == PrPdfActionType_URI) {
        PrPdfValue uri = pdfDocumentGet(file, action, "URI");
        if (uri.kind == PrPdfKind_String)
            out->uri = bytesOf(uri);
    } else if (out->type == PrPdfActionType_Named) {
        PrPdfValue name = pdfDocumentGet(file, action, "N");
        if (name.kind == PrPdfKind_Name)
            out->name = prPdfValueName(&name);
    }
    return true;
}

const PrPdfAnnotation* PR_NULLABLE prPdfPageAnnotations(const PrPdfDocument* document, uint32_t index, uint32_t* count) {
    PR_ASSERT(index < prPdfDocumentPageCount(document));
    const PdfPageAnnotations& page = pdfDocumentAnnotations(*document, index);
    *count = page.count;
    return page.count != 0 ? page.annotations : nullptr;
}

bool prPdfAnnotationShows(const PrPdfDocument* document, const PrPdfAnnotation* annotation, PrPdfIntent intent, float zoom) {
    PrPdfAnnotationFlags flags = annotation->flags;
    if (annotation->type == PrPdfAnnotationType_Popup || (flags & PrPdfAnnotationFlag_Hidden) != 0)
        return false;
    if (annotation->type == PrPdfAnnotationType_Unknown && (flags & PrPdfAnnotationFlag_Invisible) != 0)
        return false;
    if (intent == PrPdfIntent_Print ? (flags & PrPdfAnnotationFlag_Print) == 0 : (flags & PrPdfAnnotationFlag_NoView) != 0)
        return false;
    PdfOptionalContent oc{.document = document, .intent = intent, .zoom = zoom};
    return pdfOptionalContentShows(oc, annotation->dictionary);
}
