// The SVG DOM's values and lists (SVG2/types.html): SVGNumber, SVGLength, SVGAngle, SVGTransform,
// SVGPreserveAspectRatio, the points of an SVGPointList, and the list interfaces, as a binding presents them. A value
// reflects an element's attribute, is an item of a list, or is detached with a value of its own
// (SVG2/types.html#TermDetach). A list reflects an attribute's items, and synchronizes with it before each use
// (SVG2/types.html#TermSynchronizeList). Each call that the IDL lets throw returns a status for the exception: ReadOnly
// for NoModificationAllowedError, OutOfRange for IndexSizeError, Syntax for SyntaxError, InvalidData for a TypeError,
// and NotSupported for NotSupportedError.

#pragma once

#include "pr/base.h"
#include "pr/dom_geometry.h"
#include "pr/path_data.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/svg_element.h"
#include "pr/svg_types.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A value and a list, each reference counted. An item of a list holds a reference to the list, and the list's reference
// to the item is not counted: a value lives while a binding's object of it does, and its list while any of its items'
// objects does.
typedef struct PrSvgDomValue PrSvgDomValue;
typedef struct PrSvgDomList PrSvgDomList;

// The kinds of value, and of the items of a list.
enum {
    PrSvgDomKind_Number,
    PrSvgDomKind_Length,
    PrSvgDomKind_Angle,
    PrSvgDomKind_Transform,
    PrSvgDomKind_PreserveAspectRatio,
    PrSvgDomKind_Point,
    PrSvgDomKind_String,        // a list's items alone
};
typedef uint8_t PrSvgDomKind;

// A value of one kind.
typedef union PrSvgDomItem {
    float number;
    PrSvgLength length;
    PrSvgAngle angle;
    PrSvgTransform transform;
    PrSvgPreserveAspectRatio ratio;
    PrDomPoint point;
} PrSvgDomItem;

// ---------------------------------------------------------------------------------------------------------------------
// Values

// Creates a detached value of `kind` whose value is `item`. The caller holds the one reference.
PrSvgDomValue* prSvgDomValueCreate(PrSvgDomKind kind, const PrSvgDomItem* item);

// Creates a value that reflects the base value of an element's length, angle or preserveAspectRatio attribute, or its
// animated value, which is read only. The caller holds the one reference.
PrSvgDomValue* prSvgDomValueCreateReflecting(PrSvgElement* element, PrSvgAttribute attribute, PrSvgDomKind kind, bool animated);

// Adds or releases a reference. The last release frees the value.
void prSvgDomValueRetain(PrSvgDomValue* value);
void prSvgDomValueRelease(PrSvgDomValue* PR_NULLABLE value);

// The kind of the value.
PrSvgDomKind prSvgDomValueKind(const PrSvgDomValue* value);

// The element whose attribute the value reflects, itself or as an item of its list, or null for a detached value.
PrSvgElement* PR_NULLABLE prSvgDomValueElement(const PrSvgDomValue* value);

// Returns true for an animated value, which no call changes.
bool prSvgDomValueIsReadOnly(const PrSvgDomValue* value);

// The value now: its item of its list, what its attribute reads as, or its own.
PrSvgDomItem prSvgDomValueGet(PrSvgDomValue* value);

// Sets the value: its item of its list, its attribute, or its own. Returns ReadOnly for an animated value.
PrStatus prSvgDomValueSet(PrSvgDomValue* value, const PrSvgDomItem* item);

// The DOMPoint of a point, or the matrix of a transform (SVG2/coords.html#__svg__SVGTransform__matrix), that reflects
// the value, which a binding presents. The value of a reflected point or matrix is the value's
// (prSvgDomValueOfReflected).
PrDomReflected* prSvgDomValueReflected(PrSvgDomValue* value);

// The point that a DOMPoint reflects, if it reflects one, or null.
PrSvgDomValue* PR_NULLABLE prSvgDomValueOfReflected(PrDomReflected* reflected);

// --- SVGLength and SVGAngle (SVG2/types.html#InterfaceSVGLength, SVG2/types.html#InterfaceSVGAngle)

// The constant of the value's unit type, 0 for a unit that the interface has no constant for.
uint16_t prSvgDomValueUnitType(PrSvgDomValue* value);

// value: the value in user units or degrees, and valueInSpecifiedUnits, the number in the value's own unit. Setting
// value converts it to the value's unit, and setting either keeps the unit; a length of a CSS value that no unit
// expresses becomes a number.
float prSvgDomValueResolved(PrSvgDomValue* value);
float prSvgDomValueInSpecifiedUnits(PrSvgDomValue* value);
PrStatus prSvgDomValueSetResolved(PrSvgDomValue* value, float number);
PrStatus prSvgDomValueSetInSpecifiedUnits(PrSvgDomValue* value, float number);

// valueAsString, which the caller releases, and its setter, which returns Syntax for text that does not parse. A
// detached length holds a CSS function as a value that no unit expresses, and keeps its text.
PrRawString prSvgDomValueAsString(PrSvgDomValue* value);
PrStatus prSvgDomValueSetAsString(PrSvgDomValue* value, PrStringView text);

// newValueSpecifiedUnits and convertToSpecifiedUnits, which take a unit type that the interface has a constant for and
// return NotSupported for any other.
PrStatus prSvgDomValueNewSpecifiedUnits(PrSvgDomValue* value, uint16_t unitType, float number);
PrStatus prSvgDomValueConvertToSpecifiedUnits(PrSvgDomValue* value, uint16_t unitType);

// --- SVGPreserveAspectRatio (SVG2/coords.html#InterfaceSVGPreserveAspectRatio)

// Sets align or meetOrSlice, which return NotSupported for a value that names no constant but the unknown one.
PrStatus prSvgDomValueSetAlign(PrSvgDomValue* value, uint16_t align);
PrStatus prSvgDomValueSetMeetOrSlice(PrSvgDomValue* value, uint16_t meetOrSlice);

// ---------------------------------------------------------------------------------------------------------------------
// Lists (SVG2/types.html#TermListInterface)

// Creates a list of the items of an element's attribute, its base value, or its animated value, which is read only. The
// caller holds the one reference.
PrSvgDomList* prSvgDomListCreate(PrSvgElement* element, PrSvgAttribute attribute, PrSvgDomKind kind, bool animated);

// Adds or releases a reference. The last release frees the list.
void prSvgDomListRetain(PrSvgDomList* list);
void prSvgDomListRelease(PrSvgDomList* PR_NULLABLE list);

// The kind of the list's items.
PrSvgDomKind prSvgDomListKind(const PrSvgDomList* list);

// The element whose attribute the list reflects.
PrSvgElement* prSvgDomListElement(const PrSvgDomList* list);

// The number of items (length and numberOfItems).
uint32_t prSvgDomListLength(PrSvgDomList* list);

// clear(), which detaches the items' values.
PrStatus prSvgDomListClear(PrSvgDomList* list);

// getItem(index) of a list of values: the item's value, the same while it lives, with a reference for the caller.
PrStatus prSvgDomListItem(PrSvgDomList* list, uint32_t index, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out);

// initialize(newItem), insertItemBefore(newItem, index), replaceItem(newItem, index) and appendItem(newItem) of a list
// of values: each puts `given`, or a copy of it if it is not detached, in the list, and writes the item's value with a
// reference for the caller.
PrStatus prSvgDomListInitialize(PrSvgDomList* list, PrSvgDomValue* given, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out);
PrStatus prSvgDomListInsert(PrSvgDomList* list, PrSvgDomValue* given, uint32_t index,
    PrSvgDomValue* PR_NULLABLE* PR_NONNULL out);
PrStatus prSvgDomListReplace(PrSvgDomList* list, PrSvgDomValue* given, uint32_t index,
    PrSvgDomValue* PR_NULLABLE* PR_NONNULL out);
PrStatus prSvgDomListAppend(PrSvgDomList* list, PrSvgDomValue* given, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out);

// removeItem(index) of a list of values: writes the item's value, which leaves the list detached, with a reference.
PrStatus prSvgDomListRemove(PrSvgDomList* list, uint32_t index, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out);

// consolidate() of a transform list (SVG2/coords.html#__svg__SVGTransformList__consolidate): its items become one
// matrix, their product, whose value it writes with a reference, or null for an empty list.
PrStatus prSvgDomListConsolidate(PrSvgDomList* list, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out);

// The item `index` of a list of strings, valid until the list changes, or OutOfRange.
PrStatus prSvgDomListString(PrSvgDomList* list, uint32_t index, PrStringView* out);

// initialize, insertItemBefore, replaceItem, appendItem and removeItem of a list of strings. removeItem writes the
// string that it removes, which the caller releases.
PrStatus prSvgDomListInitializeString(PrSvgDomList* list, PrStringView item);
PrStatus prSvgDomListInsertString(PrSvgDomList* list, PrStringView item, uint32_t index);
PrStatus prSvgDomListReplaceString(PrSvgDomList* list, PrStringView item, uint32_t index);
PrStatus prSvgDomListAppendString(PrSvgDomList* list, PrStringView item);
PrStatus prSvgDomListRemoveString(PrSvgDomList* list, uint32_t index, PrRawString* removed);

// ---------------------------------------------------------------------------------------------------------------------
// SVGAnimatedRect's values (SVG2/types.html#InterfaceSVGAnimatedRect)

// Creates the DOMRect that reflects the base value of an element's rectangle attribute, or its animated value, which is
// read only. A missing attribute, or one in error, reads as a zero rectangle. The caller holds the one reference, which
// it releases through the reflection.
PrDomReflected* prSvgDomReflectRect(PrSvgElement* element, PrSvgAttribute attribute, bool animated);

// Creates the DOMPoint that currentTranslate returns (SVG2/struct.html#__svg__SVGSVGElement__currentTranslate), which
// reflects the translation of the svg element's magnification and panning transform, and which is read only for an svg
// element that is not outermost (SVG2/struct.html#ReadOnlyPoint). The caller holds the one reference, which it releases
// through the reflection.
PrDomReflected* prSvgDomReflectCurrentTranslate(PrSvgElement* svg);

// ---------------------------------------------------------------------------------------------------------------------
// SVGPathData (svg-paths/#InterfaceSVGPathData)

// Writes up to `capacity` commands of the path element's d attribute, its base value, up to its first error, or with
// `normalize`, those of the same path in absolute M, L, C and Z alone, and returns their number. A missing attribute
// has none.
uint32_t prSvgDomPathData(PrDomElement* path, bool normalize, PrPathDataCommand* PR_NULLABLE out, uint32_t capacity);

// A segment as script gives it, an SVGPathSegment: its type and its values.
typedef struct PrSvgPathSegment {
    PrStringView type;
    const double* PR_NULLABLE values;
    uint32_t count;
} PrSvgPathSegment;

// setPathData(pathData): sets the d attribute to the segments up to the first that is not a command of path data, of an
// unknown or a longer type, a count of values that is not the command's, or a value that is not finite, or that starts
// the path with other than a moveto. Removes the attribute if that leaves none.
PrStatus prSvgDomSetPathData(PrDomElement* path, const PrSvgPathSegment* PR_NULLABLE segments, uint32_t count);

// getPathSegmentAtLength(distance): writes the command of the d attribute that the point `distance` along the path is
// on. Returns false if the attribute has no commands.
bool prSvgDomPathSegmentAtLength(PrDomElement* path, float distance, PrPathDataCommand* out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
