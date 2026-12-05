// The SVG DOM's values and lists (pr/svg_dom.h).

#include "pr/svg_dom.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/dom.h"
#include "pr/float.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

PR_ASSUME_NONNULL_BEGIN

using namespace pr;

// The items of an attribute as they were when the list last synchronized with it, and the value of each item that the
// list has given out.
struct PrSvgDomList {
    // A value of one kind, and the text of a string, or of a detached length of a CSS function.
    struct Item {
        PrSvgDomItem value;
        PrRawString text;
    };

    PrSvgElement* element;              // holds a reference
    RawArray<Item> items;
    RawArray<PrSvgDomValue*> values;    // by position, as many as `items`; null for an item without one
    uint32_t references;
    PrSvgAttribute attribute;
    PrSvgDomKind kind;
    bool animated;
};

// A value: one that reflects an attribute, an item of a list, or a detached value with its own. Its reflection, of a
// point's DOMPoint or a transform's matrix, is at another address than the value, so that a binding can wrap both a
// transform and its matrix.
struct PrSvgDomValue {
    PrSvgElement* PR_NULLABLE element;  // holds a reference, for a value that reflects an attribute
    PrSvgDomList* PR_NULLABLE list;     // the list that the value is an item of
    uint32_t index;
    uint32_t references;
    PrSvgAttribute attribute;
    PrSvgDomKind kind;
    bool animated;                      // the animated value, which is read only
    PrSvgDomList::Item own;             // the value of a detached value
    PrDomReflected reflected;
};

namespace pr_impl {

namespace {

using Item = PrSvgDomList::Item;

PrSvgElement* retained(PrSvgElement* element) {
    prDomNodeRetain(prSvgElementAsNode(element));
    return element;
}

void release(PrSvgElement* PR_NULLABLE element) {
    if (element != nullptr)
        prDomNodeRelease(prSvgElementAsNode(element));
}

PrSvgLayer layerOf(bool animated) {
    return animated ? PrSvgLayer_Animated : PrSvgLayer_Base;
}

void itemReset(Item* item) {
    prRawStringReset(&item->text);
}

void itemsReset(RawArray<Item>* items) {
    for (uint32_t i = 0; i < items->count; ++i)
        itemReset(&items->data[i]);
    items->reset();
}

Item itemOf(const PrSvgDomItem& value) {
    return {.value = value, .text = prRawStringNull()};
}

// Reads the items of a list's attribute, of its type.
template <typename T>
void readTyped(const PrSvgDomList* list,
        uint32_t (*get)(const PrSvgElement*, PrSvgAttribute, PrSvgLayer, T* PR_NULLABLE, uint32_t),
        T PrSvgDomItem::* field, RawArray<Item>* out) {
    PrSvgLayer layer = layerOf(list->animated);
    uint32_t count = get(list->element, list->attribute, layer, nullptr, 0);
    RawArray<T> values = {};
    values.resize(count);
    get(list->element, list->attribute, layer, values.data, count);
    for (uint32_t i = 0; i < count; ++i) {
        Item item = itemOf({});
        item.value.*field = values.data[i];
        out->push(item);
    }
    values.reset();
}

void readItems(const PrSvgDomList* list, RawArray<Item>* out) {
    switch (list->kind) {
        case PrSvgDomKind_Number: readTyped(list, prSvgElementGetNumberList, &PrSvgDomItem::number, out); break;
        case PrSvgDomKind_Length: readTyped(list, prSvgElementGetLengthList, &PrSvgDomItem::length, out); break;
        case PrSvgDomKind_Transform:
            readTyped(list, prSvgElementGetTransformList, &PrSvgDomItem::transform, out);
            break;
        case PrSvgDomKind_Point: readTyped(list, prSvgElementGetPointList, &PrSvgDomItem::point, out); break;
        default: {
            uint32_t count = prSvgElementGetStringList(list->element, list->attribute, nullptr, 0);
            RawArray<PrStringView> views = {};
            views.resize(count);
            prSvgElementGetStringList(list->element, list->attribute, views.data, count);
            for (uint32_t i = 0; i < count; ++i)
                out->push({.value = {}, .text = prRawStringCopy(views.data[i])});
            views.reset();
            break;
        }
    }
}

// Writes the items of a list to its attribute.
template <typename T>
PrStatus writeTyped(PrSvgDomList* list, PrStatus (*set)(PrSvgElement*, PrSvgAttribute, const T* PR_NULLABLE, uint32_t),
        T PrSvgDomItem::* field) {
    RawArray<T> values = {};
    for (uint32_t i = 0; i < list->items.count; ++i)
        values.push(list->items.data[i].value.*field);
    PrStatus status = set(list->element, list->attribute, values.data, values.count);
    values.reset();
    return status;
}

PrStatus writeItems(PrSvgDomList* list) {
    switch (list->kind) {
        case PrSvgDomKind_Number: return writeTyped(list, prSvgElementSetNumberList, &PrSvgDomItem::number);
        case PrSvgDomKind_Length: return writeTyped(list, prSvgElementSetLengthList, &PrSvgDomItem::length);
        case PrSvgDomKind_Transform: return writeTyped(list, prSvgElementSetTransformList, &PrSvgDomItem::transform);
        case PrSvgDomKind_Point: return writeTyped(list, prSvgElementSetPointList, &PrSvgDomItem::point);
        default: {
            RawArray<PrStringView> views = {};
            for (uint32_t i = 0; i < list->items.count; ++i)
                views.push(prRawStringView(&list->items.data[i].text));
            PrStatus status = prSvgElementSetStringList(list->element, list->attribute, views.data, views.count);
            views.reset();
            return status;
        }
    }
}

void reflectedRead(PrDomReflected* reflected);
PrStatus reflectedWrite(PrDomReflected* reflected);
void reflectedRetain(PrDomReflected* reflected);
void reflectedRelease(PrDomReflected* reflected);

// The operations through which the DOMPoint of a point, or the matrix of a transform, reads and writes its value.
constexpr PrDomReflection kValueReflection = {reflectedRead, reflectedWrite, reflectedRetain, reflectedRelease};

PrSvgDomValue* valueCreate(PrSvgDomKind kind, PrSvgElement* PR_NULLABLE element, PrSvgAttribute attribute,
        bool animated, const Item& own) {
    PrSvgDomValue* value = allocZeroed<PrSvgDomValue>();
    value->reflected.reflection = &kValueReflection;
    value->kind = kind;
    value->element = element != nullptr ? retained(element) : nullptr;
    value->attribute = attribute;
    value->animated = animated;
    value->own = own;
    value->references = 1;
    return value;
}

bool isDetached(const PrSvgDomValue* value) {
    return value->list == nullptr && value->element == nullptr;
}

// Makes an item's value detached, with the value `last` (SVG2/types.html#TermDetach). The value leaves its position,
// which the caller removes or fills.
void detach(PrSvgDomValue* item, const Item& last) {
    PrSvgDomList* list = item->list;
    list->values.data[item->index] = nullptr;
    item->own = itemOf(last.value);
    item->list = nullptr;
    item->animated = false;
    prSvgDomListRelease(list);
}

// Makes a detached value the value of item `index`, which has none.
void attach(PrSvgDomList* list, PrSvgDomValue* item, uint32_t index) {
    PR_ASSERT(isDetached(item) && list->values.data[index] == nullptr);
    item->list = list;
    item->index = index;
    item->animated = list->animated;
    prSvgDomListRetain(list);
    list->values.data[index] = item;
}

// Brings the list up to date with its attribute (SVG2/types.html#TermSynchronizeList). The values of the items past the
// attribute's last are detached, with what they last had, and the rest read the attribute's items.
void listSync(PrSvgDomList* list) {
    RawArray<Item> now = {};
    readItems(list, &now);
    for (uint32_t i = now.count; i < list->values.count; ++i) {
        if (list->values.data[i] != nullptr)
            detach(list->values.data[i], list->items.data[i]);
    }
    uint32_t had = list->values.count < now.count ? list->values.count : now.count;
    list->values.resize(now.count);
    for (uint32_t i = had; i < now.count; ++i)
        list->values.data[i] = nullptr;
    itemsReset(&list->items);
    list->items = now;
}

// What a length resolves against: its element's, or nothing's for a detached length.
PrSvgLengthBasis basisOf(const PrSvgDomValue* value) {
    if (value->list != nullptr)
        return prSvgElementLengthBasis(value->list->element, value->list->attribute);
    if (value->element != nullptr)
        return prSvgElementLengthBasis(value->element, value->attribute);
    return prSvgLengthBasisDefault();
}

void renumber(PrSvgDomList* list, uint32_t from) {
    for (uint32_t i = from; i < list->values.count; ++i) {
        if (list->values.data[i] != nullptr)
            list->values.data[i]->index = i;
    }
}

// Puts `item` before item `index`, or after the last item, or in place of item `index` if `replace`, whose value is
// detached. Writes the item's position to `at`, which has no value. The caller writes the attribute.
PrStatus listPut(PrSvgDomList* list, const Item& item, uint32_t index, bool replace, uint32_t* at) {
    if (list->animated)
        return PrStatus_ReadOnly;
    listSync(list);
    if (replace && index >= list->items.count)
        return PrStatus_OutOfRange;
    Item placed = item;
    placed.text = prRawStringClone(&item.text);
    if (replace) {
        if (list->values.data[index] != nullptr)
            detach(list->values.data[index], list->items.data[index]);
        itemReset(&list->items.data[index]);
        list->items.data[index] = placed;
        *at = index;
    } else {
        *at = index < list->items.count ? index : list->items.count;
        list->items.insert(*at, placed);
        list->values.insert(*at, nullptr);
        renumber(list, *at + 1);
    }
    return PrStatus_Ok;
}

// Removes item `index`, detaching its value.
PrStatus listRemove(PrSvgDomList* list, uint32_t index) {
    if (list->animated)
        return PrStatus_ReadOnly;
    listSync(list);
    if (index >= list->items.count)
        return PrStatus_OutOfRange;
    if (list->values.data[index] != nullptr)
        detach(list->values.data[index], list->items.data[index]);
    itemReset(&list->items.data[index]);
    list->items.erase(index);
    list->values.erase(index);
    renumber(list, index);
    return writeItems(list);
}

// The value of item `index` of a synchronized list, which is made if the item has none, with a reference.
PrSvgDomValue* itemValue(PrSvgDomList* list, uint32_t index) {
    PrSvgDomValue* item = list->values.data[index];
    if (item != nullptr) {
        prSvgDomValueRetain(item);
        return item;
    }
    PrSvgDomValue* made = valueCreate(list->kind, nullptr, list->attribute, false, itemOf({}));
    attach(list, made, index);
    return made;
}

// `given` if it is detached, or else a detached copy of it whose value is `value`, with a reference.
PrSvgDomValue* itemToPlace(const PrSvgDomList* list, PrSvgDomValue* given, const PrSvgDomItem& value) {
    if (isDetached(given)) {
        prSvgDomValueRetain(given);
        return given;
    }
    return valueCreate(list->kind, nullptr, list->attribute, false, itemOf(value));
}

// Puts `given`, or a copy of it if it is not detached, before item `index`, after the last item, or in place of item
// `index` if `replace`. The copy is made first, so that an item that replaces itself is copied rather than detached by
// its own replacement and put back.
PrStatus itemPut(PrSvgDomList* list, PrSvgDomValue* given, uint32_t index, bool replace,
        PrSvgDomValue* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrSvgDomItem value = prSvgDomValueGet(given);
    PrSvgDomValue* placed = itemToPlace(list, given, value);
    uint32_t at = 0;
    PrStatus status = listPut(list, itemOf(value), index, replace, &at);
    if (status != PrStatus_Ok) {
        prSvgDomValueRelease(placed);
        return status;
    }
    attach(list, placed, at);
    *out = placed;
    return writeItems(list);
}

// The unit of each constant of SVGLength's and SVGAngle's unit types, by its value. A unit that no constant names is of
// the unknown type.
constexpr PrCssUnit kLengthUnits[] = {
    PrCssUnit_Unknown, PrCssUnit_Number, PrCssUnit_Percent, PrCssUnit_Em, PrCssUnit_Ex, PrCssUnit_Px, PrCssUnit_Cm,
    PrCssUnit_Mm, PrCssUnit_In, PrCssUnit_Pt, PrCssUnit_Pc,
};
constexpr PrCssUnit kAngleUnits[] = {PrCssUnit_Unknown, PrCssUnit_Number, PrCssUnit_Deg, PrCssUnit_Rad, PrCssUnit_Grad};

bool isLength(const PrSvgDomValue* value) {
    return value->kind == PrSvgDomKind_Length;
}

PrCssUnit unitOf(const PrSvgDomValue* value, const PrSvgDomItem& item) {
    return isLength(value) ? item.length.unit : item.angle.unit;
}

PrSvgDomItem make(const PrSvgDomValue* value, PrCssUnit unit, float number) {
    PrSvgDomItem item = {};
    if (isLength(value))
        item.length = PrSvgLength{.value = number, .unit = unit};
    else
        item.angle = PrSvgAngle{.value = number, .unit = unit};
    return item;
}

PrSvgDomItem convert(const PrSvgDomValue* value, const PrSvgDomItem& from, PrCssUnit unit) {
    PrSvgDomItem item = {};
    if (isLength(value))
        item.length = prSvgLengthConvert(from.length, unit, basisOf(value));
    else
        item.angle = prSvgAngleConvert(from.angle, unit);
    return item;
}

// Sets a value, as prSvgDomValueSet does, with the text of a detached length of a CSS function.
PrStatus setItem(PrSvgDomValue* value, const Item& item) {
    if (value->animated)
        return PrStatus_ReadOnly;
    if (value->list != nullptr)
        listSync(value->list);
    if (PrSvgDomList* list = value->list) {
        Item& at = list->items.data[value->index];
        itemReset(&at);
        at = itemOf(item.value);
        return writeItems(list);
    }
    if (value->element == nullptr) {
        itemReset(&value->own);
        value->own = {.value = item.value, .text = prRawStringClone(&item.text)};
        return PrStatus_Ok;
    }
    switch (value->kind) {
        case PrSvgDomKind_Length: return prSvgElementSetLength(value->element, value->attribute, item.value.length);
        case PrSvgDomKind_Angle: return prSvgElementSetAngle(value->element, value->attribute, item.value.angle);
        case PrSvgDomKind_PreserveAspectRatio:
            return prSvgElementSetPreserveAspectRatio(value->element, value->attribute, item.value.ratio);
        default: return PrStatus_NotSupported;
    }
}

PrSvgDomValue* valueOfReflected(PrDomReflected* reflected) {
    return reinterpret_cast<PrSvgDomValue*>(reinterpret_cast<char*>(reflected) - offsetof(PrSvgDomValue, reflected));
}

void reflectedRead(PrDomReflected* reflected) {
    PrSvgDomValue* value = valueOfReflected(reflected);
    PrSvgDomItem item = prSvgDomValueGet(value);
    if (value->kind == PrSvgDomKind_Transform)
        reflected->value.matrix = prSvgTransformMatrix(&item.transform);
    else
        reflected->value.point = item.point;
}

PrStatus reflectedWrite(PrDomReflected* reflected) {
    PrSvgDomValue* value = valueOfReflected(reflected);
    PrSvgDomItem item = {};
    if (value->kind == PrSvgDomKind_Transform)
        item.transform = prSvgTransformFromMatrix(reflected->value.matrix);
    else
        item.point = reflected->value.point;
    return prSvgDomValueSet(value, &item);
}

void reflectedRetain(PrDomReflected* reflected) {
    prSvgDomValueRetain(valueOfReflected(reflected));
}

void reflectedRelease(PrDomReflected* reflected) {
    prSvgDomValueRelease(valueOfReflected(reflected));
}

// SVGAnimatedRect's base or animated value.
struct ReflectedRect {
    PrDomReflected reflected;
    PrSvgElement* element;              // holds a reference
    PrSvgAttribute attribute;
    uint32_t references;
    bool animated;
};

ReflectedRect* rectOf(PrDomReflected* reflected) {
    return reinterpret_cast<ReflectedRect*>(reflected);
}

void rectRead(PrDomReflected* reflected) {
    ReflectedRect* rect = rectOf(reflected);
    if (!prSvgElementGetRect(rect->element, rect->attribute, layerOf(rect->animated), &reflected->value.rect))
        reflected->value.rect = PrDomRect{};
}

PrStatus rectWrite(PrDomReflected* reflected) {
    ReflectedRect* rect = rectOf(reflected);
    if (rect->animated)
        return PrStatus_ReadOnly;
    return prSvgElementSetRect(rect->element, rect->attribute, reflected->value.rect);
}

void rectRetain(PrDomReflected* reflected) {
    ++rectOf(reflected)->references;
}

void rectRelease(PrDomReflected* reflected) {
    ReflectedRect* rect = rectOf(reflected);
    if (--rect->references != 0)
        return;
    release(rect->element);
    prMemoryFree(rect);
}

constexpr PrDomReflection kRectReflection = {rectRead, rectWrite, rectRetain, rectRelease};

// currentTranslate's point, which holds a reference to its element.
struct TranslatePoint {
    PrDomReflected reflected;
    PrSvgElement* svg;
    uint32_t references;
};

TranslatePoint* translateOf(PrDomReflected* reflected) {
    return reinterpret_cast<TranslatePoint*>(reflected);
}

void translateRead(PrDomReflected* reflected) {
    PrVec2 translate = prSvgElementCurrentTranslate(translateOf(reflected)->svg);
    reflected->value.point = PrDomPoint{double(translate.x), double(translate.y), 0, 1};
}

PrStatus translateWrite(PrDomReflected* reflected) {
    PrSvgElement* svg = translateOf(reflected)->svg;
    if (prSvgElementOwnerSvgElement(svg) != nullptr)
        return PrStatus_ReadOnly;
    const PrDomPoint& point = reflected->value.point;
    prSvgElementSetCurrentTranslate(svg, PrVec2{float(point.x), float(point.y)});
    return PrStatus_Ok;
}

void translateRetain(PrDomReflected* reflected) {
    ++translateOf(reflected)->references;
}

void translateRelease(PrDomReflected* reflected) {
    TranslatePoint* point = translateOf(reflected);
    if (--point->references != 0)
        return;
    release(point->svg);
    prMemoryFree(point);
}

constexpr PrDomReflection kTranslateReflection = {translateRead, translateWrite, translateRetain, translateRelease};

// The commands of the path element's d attribute, up to the first error.
RawArray<PrPathDataCommand> commandsOf(PrDomElement* path) {
    RawArray<PrPathDataCommand> commands = {};
    PrStringView d = prDomElementGetAttribute(path, "d");
    if (d.data != nullptr) {
        commands.resize(prPathDataParse(d, nullptr, 0));
        prPathDataParse(d, commands.data, commands.count);
    }
    return commands;
}

// The command that a segment is, or a letter of zero for a segment that is no command of path data.
PrPathDataCommand commandOf(const PrSvgPathSegment& segment) {
    PrPathDataCommand command = {};
    bool valid = segment.type.size == 1 && prStringContains("MmLlHhVvCcSsQqTtAaZz", segment.type);
    valid = valid && segment.count == prPathDataArgumentCount(segment.type.data[0]);
    for (uint32_t i = 0; valid && i < segment.count; ++i) {
        valid = prF64IsFinite(segment.values[i]);
        command.arguments[i] = float(segment.values[i]);
    }
    command.letter = valid ? segment.type.data[0] : 0;
    return command;
}

// Puts a string in a list of strings, as listPut does, and writes the attribute.
PrStatus putString(PrSvgDomList* list, PrStringView text, uint32_t index, bool replace) {
    Item item = {.value = {}, .text = prRawStringCopy(text)};
    uint32_t at = 0;
    PrStatus status = listPut(list, item, index, replace, &at);
    itemReset(&item);
    return status == PrStatus_Ok ? writeItems(list) : status;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// ---------------------------------------------------------------------------------------------------------------------
// Values

PrSvgDomValue* prSvgDomValueCreate(PrSvgDomKind kind, const PrSvgDomItem* item) {
    return valueCreate(kind, nullptr, PrSvgAttribute_Unknown, false, itemOf(*item));
}

PrSvgDomValue* prSvgDomValueCreateReflecting(PrSvgElement* element, PrSvgAttribute attribute, PrSvgDomKind kind,
        bool animated) {
    return valueCreate(kind, element, attribute, animated, itemOf({}));
}

void prSvgDomValueRetain(PrSvgDomValue* value) {
    ++value->references;
}

void prSvgDomValueRelease(PrSvgDomValue* PR_NULLABLE value) {
    if (value == nullptr || --value->references != 0)
        return;
    if (PrSvgDomList* list = value->list) {
        list->values.data[value->index] = nullptr;
        prSvgDomListRelease(list);
    }
    release(value->element);
    itemReset(&value->own);
    prMemoryFree(value);
}

PrSvgDomKind prSvgDomValueKind(const PrSvgDomValue* value) {
    return value->kind;
}

PrSvgElement* PR_NULLABLE prSvgDomValueElement(const PrSvgDomValue* value) {
    return value->list != nullptr ? value->list->element : value->element;
}

bool prSvgDomValueIsReadOnly(const PrSvgDomValue* value) {
    return value->animated;
}

PrSvgDomItem prSvgDomValueGet(PrSvgDomValue* value) {
    if (value->list != nullptr)
        listSync(value->list);
    if (value->list != nullptr)
        return value->list->items.data[value->index].value;
    if (value->element == nullptr)
        return value->own.value;
    PrSvgDomItem item = {};
    PrSvgLayer layer = layerOf(value->animated);
    switch (value->kind) {
        case PrSvgDomKind_Length: prSvgElementGetLength(value->element, value->attribute, layer, &item.length); break;
        case PrSvgDomKind_Angle: prSvgElementGetAngle(value->element, value->attribute, layer, &item.angle); break;
        case PrSvgDomKind_PreserveAspectRatio:
            prSvgElementGetPreserveAspectRatio(value->element, value->attribute, layer, &item.ratio);
            break;
        default: break;
    }
    return item;
}

PrStatus prSvgDomValueSet(PrSvgDomValue* value, const PrSvgDomItem* item) {
    return setItem(value, itemOf(*item));
}

PrDomReflected* prSvgDomValueReflected(PrSvgDomValue* value) {
    return &value->reflected;
}

PrSvgDomValue* PR_NULLABLE prSvgDomValueOfReflected(PrDomReflected* reflected) {
    if (reflected->reflection != &kValueReflection)
        return nullptr;
    PrSvgDomValue* value = valueOfReflected(reflected);
    return value->kind == PrSvgDomKind_Point ? value : nullptr;
}

uint16_t prSvgDomValueUnitType(PrSvgDomValue* value) {
    const PrCssUnit* units = isLength(value) ? kLengthUnits : kAngleUnits;
    uint32_t count = isLength(value) ? countOf(kLengthUnits) : countOf(kAngleUnits);
    PrCssUnit unit = unitOf(value, prSvgDomValueGet(value));
    for (uint32_t i = 1; i < count; ++i) {
        if (units[i] == unit)
            return uint16_t(i);
    }
    return 0;
}

float prSvgDomValueResolved(PrSvgDomValue* value) {
    PrSvgDomItem item = prSvgDomValueGet(value);
    return isLength(value) ? prSvgLengthResolve(item.length, basisOf(value)) : prSvgAngleDegrees(item.angle);
}

float prSvgDomValueInSpecifiedUnits(PrSvgDomValue* value) {
    PrSvgDomItem item = prSvgDomValueGet(value);
    return isLength(value) ? item.length.value : item.angle.value;
}

PrStatus prSvgDomValueSetResolved(PrSvgDomValue* value, float number) {
    if (value->animated)
        return PrStatus_ReadOnly;
    PrCssUnit unit = unitOf(value, prSvgDomValueGet(value));
    if (isLength(value) && unit == PrCssUnit_Unknown)
        unit = PrCssUnit_Number;
    PrSvgDomItem item = {};
    if (isLength(value))
        item.length = prSvgLengthConvert(PrSvgLength{number, PrCssUnit_Number}, unit, basisOf(value));
    else
        item.angle = prSvgAngleConvert(PrSvgAngle{number, PrCssUnit_Deg}, unit);
    return prSvgDomValueSet(value, &item);
}

PrStatus prSvgDomValueSetInSpecifiedUnits(PrSvgDomValue* value, float number) {
    if (value->animated)
        return PrStatus_ReadOnly;
    PrCssUnit unit = unitOf(value, prSvgDomValueGet(value));
    if (isLength(value) && unit == PrCssUnit_Unknown)
        unit = PrCssUnit_Number;
    PrSvgDomItem item = make(value, unit, number);
    return prSvgDomValueSet(value, &item);
}

PrRawString prSvgDomValueAsString(PrSvgDomValue* value) {
    PrSvgDomItem item = prSvgDomValueGet(value);
    if (isLength(value) && value->list == nullptr && value->element != nullptr)
        return prSvgElementGetLengthText(value->element, value->attribute, layerOf(value->animated));
    if (isLength(value) && item.length.unit == PrCssUnit_Unknown)
        return prRawStringClone(&value->own.text);
    return isLength(value) ? prSvgLengthSerialize(item.length) : prSvgAngleSerialize(item.angle);
}

PrStatus prSvgDomValueSetAsString(PrSvgDomValue* value, PrStringView text) {
    if (value->animated)
        return PrStatus_ReadOnly;
    if (isLength(value) && value->list == nullptr && value->element != nullptr)
        return prSvgElementSetLengthText(value->element, value->attribute, text);
    Item item = itemOf({});
    bool parsed = false;
    if (isLength(value))
        parsed = prSvgLengthParse(text, &item.value.length);
    else
        parsed = prSvgAngleParse(text, &item.value.angle);
    if (parsed)
        return setItem(value, item);
    // A detached length holds a CSS function as a value that no unit expresses, and keeps its text.
    if (!isLength(value) || value->list != nullptr || !prSvgLengthIsCssFunction(text))
        return PrStatus_Syntax;
    item.value.length = PrSvgLength{.value = 0, .unit = PrCssUnit_Unknown};
    item.text = prRawStringCopy(prStringTrim(text));
    PrStatus status = setItem(value, item);
    itemReset(&item);
    return status;
}

PrStatus prSvgDomValueNewSpecifiedUnits(PrSvgDomValue* value, uint16_t unitType, float number) {
    uint32_t count = isLength(value) ? countOf(kLengthUnits) : countOf(kAngleUnits);
    if (value->animated)
        return PrStatus_ReadOnly;
    if (unitType == 0 || unitType >= count)
        return PrStatus_NotSupported;
    PrSvgDomItem item = make(value, (isLength(value) ? kLengthUnits : kAngleUnits)[unitType], number);
    return prSvgDomValueSet(value, &item);
}

PrStatus prSvgDomValueConvertToSpecifiedUnits(PrSvgDomValue* value, uint16_t unitType) {
    uint32_t count = isLength(value) ? countOf(kLengthUnits) : countOf(kAngleUnits);
    if (value->animated)
        return PrStatus_ReadOnly;
    if (unitType == 0 || unitType >= count)
        return PrStatus_NotSupported;
    PrSvgDomItem from = prSvgDomValueGet(value);
    // A CSS value that no unit expresses cannot be converted.
    if (isLength(value) && from.length.unit == PrCssUnit_Unknown)
        return PrStatus_NotSupported;
    PrSvgDomItem item = convert(value, from, (isLength(value) ? kLengthUnits : kAngleUnits)[unitType]);
    return prSvgDomValueSet(value, &item);
}

PrStatus prSvgDomValueSetAlign(PrSvgDomValue* value, uint16_t align) {
    if (value->animated)
        return PrStatus_ReadOnly;
    if (align == 0 || align > PrSvgAlign_XMaxYMax)
        return PrStatus_NotSupported;
    PrSvgDomItem item = prSvgDomValueGet(value);
    item.ratio.align = uint8_t(align);
    return prSvgDomValueSet(value, &item);
}

PrStatus prSvgDomValueSetMeetOrSlice(PrSvgDomValue* value, uint16_t meetOrSlice) {
    if (value->animated)
        return PrStatus_ReadOnly;
    if (meetOrSlice == 0 || meetOrSlice > PrSvgMeetOrSlice_Slice)
        return PrStatus_NotSupported;
    PrSvgDomItem item = prSvgDomValueGet(value);
    item.ratio.meetOrSlice = uint8_t(meetOrSlice);
    return prSvgDomValueSet(value, &item);
}

// ---------------------------------------------------------------------------------------------------------------------
// Lists

PrSvgDomList* prSvgDomListCreate(PrSvgElement* element, PrSvgAttribute attribute, PrSvgDomKind kind, bool animated) {
    PrSvgDomList* list = allocZeroed<PrSvgDomList>();
    list->element = retained(element);
    list->attribute = attribute;
    list->kind = kind;
    list->animated = animated;
    list->references = 1;
    return list;
}

void prSvgDomListRetain(PrSvgDomList* list) {
    ++list->references;
}

void prSvgDomListRelease(PrSvgDomList* PR_NULLABLE list) {
    if (list == nullptr || --list->references != 0)
        return;
    // Each item holds a reference to its list, so none is left.
    release(list->element);
    itemsReset(&list->items);
    list->values.reset();
    prMemoryFree(list);
}

PrSvgDomKind prSvgDomListKind(const PrSvgDomList* list) {
    return list->kind;
}

PrSvgElement* prSvgDomListElement(const PrSvgDomList* list) {
    return list->element;
}

uint32_t prSvgDomListLength(PrSvgDomList* list) {
    listSync(list);
    return list->items.count;
}

PrStatus prSvgDomListClear(PrSvgDomList* list) {
    if (list->animated)
        return PrStatus_ReadOnly;
    listSync(list);
    for (uint32_t i = 0; i < list->values.count; ++i) {
        if (list->values.data[i] != nullptr)
            detach(list->values.data[i], list->items.data[i]);
    }
    list->values.clear();
    itemsReset(&list->items);
    return writeItems(list);
}

PrStatus prSvgDomListItem(PrSvgDomList* list, uint32_t index, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    listSync(list);
    if (index >= list->items.count)
        return PrStatus_OutOfRange;
    *out = itemValue(list, index);
    return PrStatus_Ok;
}

PrStatus prSvgDomListInitialize(PrSvgDomList* list, PrSvgDomValue* given, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (list->animated)
        return PrStatus_ReadOnly;
    // The copy is made first, so that an item of the list is copied too.
    PrSvgDomValue* placed = itemToPlace(list, given, prSvgDomValueGet(given));
    prSvgDomListClear(list);
    PrStatus status = itemPut(list, placed, 0, false, out);
    prSvgDomValueRelease(placed);
    return status;
}

PrStatus prSvgDomListInsert(PrSvgDomList* list, PrSvgDomValue* given, uint32_t index,
        PrSvgDomValue* PR_NULLABLE* PR_NONNULL out) {
    return itemPut(list, given, index, false, out);
}

PrStatus prSvgDomListReplace(PrSvgDomList* list, PrSvgDomValue* given, uint32_t index,
        PrSvgDomValue* PR_NULLABLE* PR_NONNULL out) {
    return itemPut(list, given, index, true, out);
}

PrStatus prSvgDomListAppend(PrSvgDomList* list, PrSvgDomValue* given, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out) {
    listSync(list);
    return itemPut(list, given, list->items.count, false, out);
}

PrStatus prSvgDomListRemove(PrSvgDomList* list, uint32_t index, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (list->animated)
        return PrStatus_ReadOnly;
    listSync(list);
    if (index >= list->items.count)
        return PrStatus_OutOfRange;
    PrSvgDomValue* item = itemValue(list, index);
    PrStatus status = listRemove(list, index);
    if (status != PrStatus_Ok) {
        prSvgDomValueRelease(item);
        return status;
    }
    *out = item;
    return PrStatus_Ok;
}

PrStatus prSvgDomListConsolidate(PrSvgDomList* list, PrSvgDomValue* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (list->animated)
        return PrStatus_ReadOnly;
    listSync(list);
    if (list->items.count == 0)
        return PrStatus_Ok;
    PrDomMatrix product = prDomMatrixIdentity();
    for (uint32_t i = 0; i < list->items.count; ++i) {
        PrDomMatrix matrix = prSvgTransformMatrix(&list->items.data[i].value.transform);
        prDomMatrixMultiply(&product, &matrix);
    }
    PrSvgDomItem item = {};
    item.transform = prSvgTransformFromMatrix(product);
    PrSvgDomValue* single = valueCreate(PrSvgDomKind_Transform, nullptr, list->attribute, false, itemOf(item));
    PrStatus status = prSvgDomListClear(list);
    if (status == PrStatus_Ok)
        status = itemPut(list, single, 0, false, out);
    prSvgDomValueRelease(single);
    return status;
}

PrStatus prSvgDomListString(PrSvgDomList* list, uint32_t index, PrStringView* out) {
    *out = {};
    listSync(list);
    if (index >= list->items.count)
        return PrStatus_OutOfRange;
    *out = prRawStringView(&list->items.data[index].text);
    return PrStatus_Ok;
}

PrStatus prSvgDomListInitializeString(PrSvgDomList* list, PrStringView item) {
    PrStatus status = prSvgDomListClear(list);
    return status == PrStatus_Ok ? putString(list, item, 0, false) : status;
}

PrStatus prSvgDomListInsertString(PrSvgDomList* list, PrStringView item, uint32_t index) {
    return putString(list, item, index, false);
}

PrStatus prSvgDomListReplaceString(PrSvgDomList* list, PrStringView item, uint32_t index) {
    return putString(list, item, index, true);
}

PrStatus prSvgDomListAppendString(PrSvgDomList* list, PrStringView item) {
    listSync(list);
    return putString(list, item, list->items.count, false);
}

PrStatus prSvgDomListRemoveString(PrSvgDomList* list, uint32_t index, PrRawString* removed) {
    *removed = prRawStringNull();
    if (list->animated)
        return PrStatus_ReadOnly;
    listSync(list);
    if (index >= list->items.count)
        return PrStatus_OutOfRange;
    *removed = prRawStringClone(&list->items.data[index].text);
    PrStatus status = listRemove(list, index);
    if (status != PrStatus_Ok)
        prRawStringReset(removed);
    return status;
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGAnimatedRect's values

PrDomReflected* prSvgDomReflectRect(PrSvgElement* element, PrSvgAttribute attribute, bool animated) {
    ReflectedRect* rect = allocZeroed<ReflectedRect>();
    *rect = {
        .reflected = {.reflection = &kRectReflection, .value = {}},
        .element = retained(element),
        .attribute = attribute,
        .references = 1,
        .animated = animated,
    };
    return &rect->reflected;
}

PrDomReflected* prSvgDomReflectCurrentTranslate(PrSvgElement* svg) {
    TranslatePoint* point = allocZeroed<TranslatePoint>();
    *point = {.reflected = {.reflection = &kTranslateReflection, .value = {}}, .svg = retained(svg), .references = 1};
    return &point->reflected;
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGPathData

uint32_t prSvgDomPathData(PrDomElement* path, bool normalize, PrPathDataCommand* PR_NULLABLE out, uint32_t capacity) {
    RawArray<PrPathDataCommand> commands = commandsOf(path);
    uint32_t count = commands.count;
    if (normalize) {
        count = prPathDataNormalize(commands.data, commands.count, out, capacity);
    } else {
        for (uint32_t i = 0; i < count && i < capacity; ++i)
            out[i] = commands.data[i];
    }
    commands.reset();
    return count;
}

PrStatus prSvgDomSetPathData(PrDomElement* path, const PrSvgPathSegment* PR_NULLABLE segments, uint32_t count) {
    RawArray<PrPathDataCommand> commands = {};
    for (uint32_t i = 0; i < count; ++i) {
        PrPathDataCommand command = commandOf(segments[i]);
        bool moveto = command.letter == 'M' || command.letter == 'm';
        if (command.letter == 0 || (commands.count == 0 && !moveto))
            break;
        commands.push(command);
    }
    PrStatus status = PrStatus_Ok;
    if (commands.count == 0) {
        prDomElementRemoveAttribute(path, "d");
    } else {
        PrRawString d = prRawStringNull();
        prPathDataWrite(commands.data, commands.count, &d);
        status = prDomElementSetAttribute(path, "d", prRawStringView(&d));
        prRawStringReset(&d);
    }
    commands.reset();
    return status;
}

bool prSvgDomPathSegmentAtLength(PrDomElement* path, float distance, PrPathDataCommand* out) {
    RawArray<PrPathDataCommand> commands = commandsOf(path);
    uint32_t index = prPathDataSegmentAtLength(commands.data, commands.count, distance);
    bool found = index < commands.count;
    if (found)
        *out = commands.data[index];
    commands.reset();
    return found;
}

PR_ASSUME_NONNULL_END
