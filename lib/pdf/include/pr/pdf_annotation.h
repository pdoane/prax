// PDF annotations (ISO 32000-2, 12.5) and the interactive form fields that widget annotations show (12.7): what each
// page's annotations are, where its links lead, and what its fields hold, for a viewer that draws, hit tests and
// navigates them, and for accessibility, which presents them. pr/pdf_draw.h draws them.
//
// A page's annotations are read the first time that they are asked for, and the document keeps them, so that what is
// returned is valid while the document is. A field's attributes that are inheritable (Table 226: FT, Ff, V and DV, and
// DA and Q of variable text) are found on the widget, or on the nearest of its parents that has them, and a field's
// name is the partial names of the field and its ancestors joined by periods (12.7.4.2).

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/pdf.h"
#include "pr/pdf_document.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// ---------------------------------------------------------------------------------------------------------------------
// Annotations

// The types of annotation (ISO 32000-2, Table 171), by their subtypes, and Unknown for any other subtype.
enum {
    PrPdfAnnotationType_Unknown,
    PrPdfAnnotationType_Text,
    PrPdfAnnotationType_Link,
    PrPdfAnnotationType_FreeText,
    PrPdfAnnotationType_Line,
    PrPdfAnnotationType_Square,
    PrPdfAnnotationType_Circle,
    PrPdfAnnotationType_Polygon,
    PrPdfAnnotationType_PolyLine,
    PrPdfAnnotationType_Highlight,
    PrPdfAnnotationType_Underline,
    PrPdfAnnotationType_Squiggly,
    PrPdfAnnotationType_StrikeOut,
    PrPdfAnnotationType_Caret,
    PrPdfAnnotationType_Stamp,
    PrPdfAnnotationType_Ink,
    PrPdfAnnotationType_Popup,
    PrPdfAnnotationType_FileAttachment,
    PrPdfAnnotationType_Sound,
    PrPdfAnnotationType_Movie,
    PrPdfAnnotationType_Screen,
    PrPdfAnnotationType_Widget,
    PrPdfAnnotationType_PrinterMark,
    PrPdfAnnotationType_TrapNet,
    PrPdfAnnotationType_Watermark,
    PrPdfAnnotationType_3D,
    PrPdfAnnotationType_Redact,
    PrPdfAnnotationType_Projection,
    PrPdfAnnotationType_RichMedia,
    PrPdfAnnotationType_Count,
};
typedef uint8_t PrPdfAnnotationType;

// Returns the subtype of `type`, as "FreeText", or the null view for Unknown.
PrStringView prPdfAnnotationTypeName(PrPdfAnnotationType type);

// The flags of an annotation's F (ISO 32000-2, Table 167).
enum {
    PrPdfAnnotationFlag_Invisible = 1u << 0,        // an annotation of a type that is not known does not show
    PrPdfAnnotationFlag_Hidden = 1u << 1,           // neither shows nor prints
    PrPdfAnnotationFlag_Print = 1u << 2,            // prints
    PrPdfAnnotationFlag_NoZoom = 1u << 3,           // keeps its size as the page zooms, its top left corner in place
    PrPdfAnnotationFlag_NoRotate = 1u << 4,         // keeps upright as the page rotates, its top left corner in place
    PrPdfAnnotationFlag_NoView = 1u << 5,           // does not show, but may print
    PrPdfAnnotationFlag_ReadOnly = 1u << 6,
    PrPdfAnnotationFlag_Locked = 1u << 7,
    PrPdfAnnotationFlag_ToggleNoView = 1u << 8,
    PrPdfAnnotationFlag_LockedContents = 1u << 9,
};
typedef uint32_t PrPdfAnnotationFlags;

// The types of action (ISO 32000-2, Table 201), and Unknown for any other.
enum {
    PrPdfActionType_None,
    PrPdfActionType_GoTo,
    PrPdfActionType_GoToR,
    PrPdfActionType_GoToE,
    PrPdfActionType_GoToDp,
    PrPdfActionType_Launch,
    PrPdfActionType_Thread,
    PrPdfActionType_URI,
    PrPdfActionType_Sound,
    PrPdfActionType_Movie,
    PrPdfActionType_Hide,
    PrPdfActionType_Named,
    PrPdfActionType_SubmitForm,
    PrPdfActionType_ResetForm,
    PrPdfActionType_ImportData,
    PrPdfActionType_SetOCGState,
    PrPdfActionType_Rendition,
    PrPdfActionType_Trans,
    PrPdfActionType_GoTo3DView,
    PrPdfActionType_JavaScript,
    PrPdfActionType_RichMediaExecute,
    PrPdfActionType_Unknown,
};
typedef uint8_t PrPdfActionType;

// What activating an annotation or an outline item does: the action of its A (ISO 32000-2, 12.6), or going to its Dest
// (12.3.3, 12.5.6.5). A destination within the document, of a Dest or a GoTo action's D, is resolved; a structure
// destination (SD) is not followed, but its D is. The URI is the bytes of a URI action's URI, which are 7-bit ASCII,
// and a Named action's name is one such as NextPage (Table 211); both are bytes that the file holds.
typedef struct PrPdfAction {
    PrPdfActionType type;
    PrPdfDestination destination;   // GoTo: where it leads, which may be no page
    PrStringView uri;               // URI
    PrStringView name;              // Named
} PrPdfAction;

// The types of form field (ISO 32000-2, Table 226), by their FT.
enum {
    PrPdfFieldType_None,            // a widget of no field, or of a field of no known type
    PrPdfFieldType_Button,
    PrPdfFieldType_Text,
    PrPdfFieldType_Choice,
    PrPdfFieldType_Signature,
};
typedef uint8_t PrPdfFieldType;

// The flags of a field's Ff (ISO 32000-2, Tables 227, 229, 230 and 232). Bits of one type of field mean nothing for
// another, and a few bits are shared: 1 << 25 is RadiosInUnison for a button and RichText for a text field.
enum {
    PrPdfFieldFlag_ReadOnly = 1u << 0,
    PrPdfFieldFlag_Required = 1u << 1,
    PrPdfFieldFlag_NoExport = 1u << 2,
    PrPdfFieldFlag_Multiline = 1u << 12,
    PrPdfFieldFlag_Password = 1u << 13,
    PrPdfFieldFlag_NoToggleToOff = 1u << 14,
    PrPdfFieldFlag_Radio = 1u << 15,
    PrPdfFieldFlag_Pushbutton = 1u << 16,
    PrPdfFieldFlag_Combo = 1u << 17,
    PrPdfFieldFlag_Edit = 1u << 18,
    PrPdfFieldFlag_Sort = 1u << 19,
    PrPdfFieldFlag_FileSelect = 1u << 20,
    PrPdfFieldFlag_MultiSelect = 1u << 21,
    PrPdfFieldFlag_DoNotSpellCheck = 1u << 22,
    PrPdfFieldFlag_DoNotScroll = 1u << 23,
    PrPdfFieldFlag_Comb = 1u << 24,
    PrPdfFieldFlag_RadiosInUnison = 1u << 25,
    PrPdfFieldFlag_RichText = 1u << 25,
    PrPdfFieldFlag_CommitOnSelChange = 1u << 26,
};
typedef uint32_t PrPdfFieldFlags;

// The form field that a widget annotation shows (ISO 32000-2, 12.7.4). Its value is text: a text field's V; a choice
// field's selected option, the text that the option shows, or its export value where it shows none, the first of
// several; and a button's V, the name of the state that it is in. A check box or radio button is on when its widget is
// in a state other than Off (AS), and its on state is the state of its normal appearance other than Off, which is what
// its field's value is when it is on (12.7.5.2.3).
typedef struct PrPdfField {
    PrPdfReference object;          // the terminal field: the nearest of the widget and its parents that has a T
    PrPdfFieldType type;
    PrPdfFieldFlags flags;
    PrStringView name;              // the fully qualified name, as UTF-8
    PrStringView alternateName;     // TU, as UTF-8
    PrStringView value;             // as UTF-8
    PrStringView onState;           // a check box's or radio button's
    bool on;                        // a check box or radio button that is on
    uint32_t maxLength;             // a text field's MaxLen, or zero for none
} PrPdfField;

// An annotation of a page (ISO 32000-2, 12.5.2), in the order of the page's Annots. Its strings are UTF-8.
typedef struct PrPdfAnnotation {
    PrPdfReference object;          // the annotation, or number kPrPdfObjectNone for a direct dictionary
    PrPdfValue dictionary;
    PrPdfAnnotationType type;
    PrPdfAnnotationFlags flags;
    PrRect rect;                    // Rect, in the page's default user space, normalized; empty if it has none
    PrStringView contents;          // Contents: its text, or a description of what it shows
    PrStringView name;              // NM
    PrPdfAction action;             // what activating it does (A, or a link's Dest)
    PrPdfField field;               // the field of a widget, of type None for any other annotation
} PrPdfAnnotation;

// Reads what activating `holder`, an annotation or an outline item, does into `*out`: its Dest, or else its A. Returns
// false, with `*out` an action of type None, if it has neither.
bool prPdfDocumentAction(const PrPdfDocument* document, const PrPdfValue* holder, PrPdfAction* out);

// Returns the annotations of the page at `index` and writes their number to `*count`, or returns null and writes zero
// if it has none. They are read the first time that they are asked for, and are valid while the document is. An entry
// of Annots that is not a dictionary is skipped.
const PrPdfAnnotation* PR_NULLABLE prPdfPageAnnotations(const PrPdfDocument* document, uint32_t index, uint32_t* count);

// Returns true if `annotation` shows for `intent` at `zoom` (ISO 32000-2, 12.5.3): for a display, unless it is Hidden
// or NoView, and for print, if it is Print and not Hidden; and in either case, not if its type is not known and it is
// Invisible, nor if it is a Popup, which a viewer shows as its own window and which draws nothing on the page, nor if
// optional content that is off hides it (OC, 8.11.3.3). Zoom is the magnification that the page shows at, which an
// optional content group's usage by zoom depends on.
bool prPdfAnnotationShows(const PrPdfDocument* document, const PrPdfAnnotation* annotation, PrPdfIntent intent, float zoom);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
