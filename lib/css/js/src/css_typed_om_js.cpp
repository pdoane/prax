// The CSS Typed OM's binding to lib/js.
//
// A Typed OM object's handle holds its own fields, and the objects that it holds in slots, which the collector visits
// through its wrapper, so script sees the same objects that it stored. The engine's values are PrCssValue: a member
// that computes converts the objects into a PrCssValue and calls C, and a value that C returns is reified into new
// objects according to the rules of the interfaces.
//
// css-typed-om-1 - https://drafts.css-houdini.org/css-typed-om-1/

#include "css/js/src/css_typed_om_js.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/color_space.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/js_binding.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "css/js/src/css_js_lifetime.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Objects

// The interface of an object, which determines what it holds. A numeric value is an object of a kind from Unit to
// Clamp, and a transform component is an object of a kind from Translate to Matrix.
enum {
    TypedKind_Style,               // CSSStyleValue: a value that no subclass describes, held in `value`
    TypedKind_Keyword,             // CSSKeywordValue, with its value in `text`
    TypedKind_Unparsed,            // CSSUnparsedValue, whose segments are strings and variable references

    // CSSVariableReferenceValue. `text` is the custom property's name, and the fallback is an unparsed value or none.
    TypedKind_VariableReference,

    TypedKind_Unit,                // CSSUnitValue, with `number` in `unit`
    TypedKind_Sum,                 // CSSMathSum, of one or more numeric values in a CSSNumericArray
    TypedKind_Product,             // CSSMathProduct, likewise
    TypedKind_Negate,              // CSSMathNegate, of one numeric value
    TypedKind_Invert,              // CSSMathInvert, of one numeric value
    TypedKind_Min,                 // CSSMathMin, of one or more numeric values in a CSSNumericArray
    TypedKind_Max,                 // CSSMathMax, likewise
    TypedKind_Clamp,               // CSSMathClamp: its lower bound, value and upper bound
    TypedKind_Transform,           // CSSTransformValue, of its components
    TypedKind_Translate,           // CSSTranslate: x, y and z
    TypedKind_Rotate,              // CSSRotate: x, y, z and the angle
    TypedKind_Scale,               // CSSScale: x, y and z
    TypedKind_Skew,                // CSSSkew: ax and ay
    TypedKind_SkewX,               // CSSSkewX: ax
    TypedKind_SkewY,               // CSSSkewY: ay
    TypedKind_Perspective,         // CSSPerspective: its length, a numeric value or the keyword none
    TypedKind_Matrix,              // CSSMatrixComponent: its DOMMatrix
    TypedKind_Image,               // CSSImageValue, which `value` holds

    // A CSSColorValue written with `colorFunction`. It holds its channels and its alpha or, for a CSSColor, its color
    // space, the observable array of its channels, and its alpha.
    TypedKind_Color,

    TypedKind_NumericArray,        // CSSNumericArray, of numeric values
};
typedef uint8_t TypedKind;

// The function that a color value is written with, which decides its interface (css-typed-om-1/#colorvalue-objects):
// CSSColor for color(), and otherwise the interface named after the function.
enum {
    ColorFunction_Rgb,
    ColorFunction_Hsl,
    ColorFunction_Hwb,
    ColorFunction_Lab,
    ColorFunction_Lch,
    ColorFunction_Oklab,
    ColorFunction_Oklch,
    ColorFunction_Color,
};
typedef uint8_t ColorFunction;

// What a channel of a color value holds besides a keyword, and what a number given for it means
// (css-typed-om-1/#typedefdef-csscolorrgbcomp and the types after it).
enum {
    ChannelType_RgbComp,   // a number or a percentage, where a given number is a fraction
    ChannelType_Percent,   // a percentage, where a given number is a fraction
    ChannelType_Number,    // a number
    ChannelType_Angle,     // an angle, where a given number is in degrees
};
typedef uint8_t ChannelType;

// The name of the function that a color value is written with, by ColorFunction.
constexpr PrStringView kColorFunctionNames[] = {"rgb", "hsl", "hwb", "lab", "lch", "oklab", "oklch", "color"};

// The types of the channels of a color value before its alpha, by ColorFunction.
constexpr ChannelType kColorChannels[][3] = {
    {ChannelType_RgbComp, ChannelType_RgbComp, ChannelType_RgbComp}, // rgb
    {ChannelType_Angle, ChannelType_Percent, ChannelType_Percent},   // hsl
    {ChannelType_Angle, ChannelType_Percent, ChannelType_Percent},   // hwb
    {ChannelType_Percent, ChannelType_Number, ChannelType_Number},   // lab
    {ChannelType_Percent, ChannelType_Percent, ChannelType_Angle},   // lch
    {ChannelType_Percent, ChannelType_Number, ChannelType_Number},   // oklab
    {ChannelType_Percent, ChannelType_Percent, ChannelType_Angle},   // oklch
    {ChannelType_Percent, ChannelType_Percent, ChannelType_Percent}, // color
};

// The type of the channel at `index` of a color value written with `function`, counting its channels and then its
// alpha.
ChannelType channelType(ColorFunction function, uint32_t index) {
    return index < 3 ? kColorChannels[function][index] : ChannelType_Percent;
}

bool isNumeric(TypedKind kind) {
    return kind >= TypedKind_Unit && kind <= TypedKind_Clamp;
}

bool isComponent(TypedKind kind) {
    return kind >= TypedKind_Translate && kind <= TypedKind_Matrix;
}

// The fields that a Typed OM object holds itself, and the objects that it holds, as its kind describes them.
struct TypedObject {
    TypedKind kind;
    PrCssUnit unit;
    ColorFunction colorFunction;
    bool is2D;
    double number;
    PrRawString text;
    PrCssDeclarationName property;   // the property that a style value is a value of
    PrCssValue* PR_NULLABLE value;   // the trees of a style value or an image
    RawArray<PrJsSlot> held;
    bool hasType;                    // true if it is a numeric value, whose type is `type`, which
    PrCssNumericType type;           // is checked at creation and never changes afterward
    void* PR_NULLABLE wrapper;       // the wrapper, which the heap keeps here (PrJsHostClass::wrapperSlotFn)
};

TypedObject* typedOfHandle(void* handle) {
    return static_cast<TypedObject*>(handle);
}

void destroyTyped(void* handle) {
    TypedObject* object = typedOfHandle(handle);
    prRawStringReset(&object->text);
    prCssDeclarationNameReset(&object->property);
    prCssValueDestroy(object->value);
    object->held.reset();
    prMemoryFree(object);
}

bool heldIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    (void)realm;
    TypedObject* object = typedOfHandle(handle);
    if (index >= object->held.count)
        return false;
    *out = object->held.data[index].value;
    return true;
}

bool heldSetIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue value);

// Whether a class's objects are lists, whose indexed properties are what the object holds, and whether script sets
// them.
enum {
    Indexing_None,
    Indexing_Read,
    Indexing_Write,
};
typedef uint8_t Indexing;

// The classes of the Typed OM's objects, which derive from one that no interface names, so that one class finds every
// object.
constexpr PrJsHostClass typedClass(PrStringView name, const PrJsHostClass* PR_NULLABLE parent,
        Indexing indexing = Indexing_None) {
    return {
        .name = name,
        .parent = parent,
        .releaseFn = destroyTyped,
        .traceFn = [](void* handle, PrJsTracer* tracer) {
            const TypedObject* object = typedOfHandle(handle);
            for (uint32_t i = 0; i < object->held.count; ++i)
                prJsTracerVisit(tracer, object->held.data[i].value);
        },
        .wrapperSlotFn = [](void* handle) -> void* PR_NULLABLE* { return &typedOfHandle(handle)->wrapper; },
        .indexFn = indexing != Indexing_None ? heldIndex : nullptr,
        .indexSetFn = indexing == Indexing_Write ? heldSetIndex : nullptr,
    };
}

constexpr PrJsHostClass kTypedClass = typedClass("CSSTypedObject", nullptr);
constexpr PrJsHostClass kStyleValueClass = typedClass("CSSStyleValue", &kTypedClass);
constexpr PrJsHostClass kKeywordClass = typedClass("CSSKeywordValue", &kStyleValueClass);
constexpr PrJsHostClass kUnparsedClass = typedClass("CSSUnparsedValue", &kStyleValueClass, Indexing_Write);
constexpr PrJsHostClass kVariableClass = typedClass("CSSVariableReferenceValue", &kTypedClass);
constexpr PrJsHostClass kNumericClass = typedClass("CSSNumericValue", &kStyleValueClass);
constexpr PrJsHostClass kUnitClass = typedClass("CSSUnitValue", &kNumericClass);
constexpr PrJsHostClass kMathClass = typedClass("CSSMathValue", &kNumericClass);
constexpr PrJsHostClass kSumClass = typedClass("CSSMathSum", &kMathClass);
constexpr PrJsHostClass kProductClass = typedClass("CSSMathProduct", &kMathClass);
constexpr PrJsHostClass kNegateClass = typedClass("CSSMathNegate", &kMathClass);
constexpr PrJsHostClass kInvertClass = typedClass("CSSMathInvert", &kMathClass);
constexpr PrJsHostClass kMinClass = typedClass("CSSMathMin", &kMathClass);
constexpr PrJsHostClass kMaxClass = typedClass("CSSMathMax", &kMathClass);
constexpr PrJsHostClass kClampClass = typedClass("CSSMathClamp", &kMathClass);
constexpr PrJsHostClass kNumericArrayClass = typedClass("CSSNumericArray", &kTypedClass, Indexing_Read);
constexpr PrJsHostClass kTransformClass = typedClass("CSSTransformValue", &kStyleValueClass, Indexing_Write);
constexpr PrJsHostClass kComponentClass = typedClass("CSSTransformComponent", &kTypedClass);
constexpr PrJsHostClass kTranslateClass = typedClass("CSSTranslate", &kComponentClass);
constexpr PrJsHostClass kRotateClass = typedClass("CSSRotate", &kComponentClass);
constexpr PrJsHostClass kScaleClass = typedClass("CSSScale", &kComponentClass);
constexpr PrJsHostClass kSkewClass = typedClass("CSSSkew", &kComponentClass);
constexpr PrJsHostClass kSkewXClass = typedClass("CSSSkewX", &kComponentClass);
constexpr PrJsHostClass kSkewYClass = typedClass("CSSSkewY", &kComponentClass);
constexpr PrJsHostClass kPerspectiveClass = typedClass("CSSPerspective", &kComponentClass);
constexpr PrJsHostClass kMatrixComponentClass = typedClass("CSSMatrixComponent", &kComponentClass);
constexpr PrJsHostClass kImageClass = typedClass("CSSImageValue", &kStyleValueClass);
constexpr PrJsHostClass kColorValueClass = typedClass("CSSColorValue", &kStyleValueClass);
constexpr PrJsHostClass kRgbClass = typedClass("CSSRGB", &kColorValueClass);
constexpr PrJsHostClass kHslClass = typedClass("CSSHSL", &kColorValueClass);
constexpr PrJsHostClass kHwbClass = typedClass("CSSHWB", &kColorValueClass);
constexpr PrJsHostClass kLabClass = typedClass("CSSLab", &kColorValueClass);
constexpr PrJsHostClass kLchClass = typedClass("CSSLCH", &kColorValueClass);
constexpr PrJsHostClass kOklabClass = typedClass("CSSOKLab", &kColorValueClass);
constexpr PrJsHostClass kOklchClass = typedClass("CSSOKLCH", &kColorValueClass);
constexpr PrJsHostClass kColorClass = typedClass("CSSColor", &kColorValueClass);

// The class of a color value of each ColorFunction.
constexpr const PrJsHostClass* PR_NONNULL kColorClasses[] = {
    &kRgbClass, &kHslClass, &kHwbClass, &kLabClass, &kLchClass, &kOklabClass, &kOklchClass, &kColorClass,
};

// The class of each kind of object.
constexpr const PrJsHostClass* PR_NONNULL kKindClasses[] = {
    &kStyleValueClass,      // Style
    &kKeywordClass,         // Keyword
    &kUnparsedClass,        // Unparsed
    &kVariableClass,        // VariableReference
    &kUnitClass,            // Unit
    &kSumClass,             // Sum
    &kProductClass,         // Product
    &kNegateClass,          // Negate
    &kInvertClass,          // Invert
    &kMinClass,             // Min
    &kMaxClass,             // Max
    &kClampClass,           // Clamp
    &kTransformClass,       // Transform
    &kTranslateClass,       // Translate
    &kRotateClass,          // Rotate
    &kScaleClass,           // Scale
    &kSkewClass,            // Skew
    &kSkewXClass,           // SkewX
    &kSkewYClass,           // SkewY
    &kPerspectiveClass,     // Perspective
    &kMatrixComponentClass, // Matrix
    &kImageClass,           // Image
    &kColorValueClass,      // Color, whose class is its function's (kColorClasses)
    &kNumericArrayClass,    // NumericArray
};

// StylePropertyMapReadOnly and StylePropertyMap, whose handles are Owneds of declaration blocks.
constexpr PrJsHostClass kMapReadOnlyClass = {
    .name = "StylePropertyMapReadOnly",
    .releaseFn = cssJsOwnedRelease,
    .rootFn = cssJsOwnedRoot,
};

constexpr PrJsHostClass kMapClass = {
    .name = "StylePropertyMap",
    .parent = &kMapReadOnlyClass,
    .releaseFn = cssJsOwnedRelease,
    .rootFn = cssJsOwnedRoot,
};

TypedObject typedFields(TypedKind kind, PrCssUnit unit = PrCssUnit_Number, double number = 0, bool is2D = false) {
    TypedObject object = {};
    object.kind = kind;
    object.unit = unit;
    object.number = number;
    object.is2D = is2D;
    object.property = prCssDeclarationNameFromProperty(PrCssProperty_Count);
    return object;
}

TypedObject* PR_NULLABLE typedOf(PrJsValue value) {
    return static_cast<TypedObject*>(prJsValueHandle(value, &kTypedClass));
}

// The object that the call's `this` is, of `hostClass` or a class derived from it, or null with a TypeError thrown.
TypedObject* PR_NULLABLE typedThis(PrJsCall* call, const PrJsHostClass* hostClass) {
    return static_cast<TypedObject*>(prJsCallThisHandle(call, hostClass));
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

bool rangeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_RangeError, message);
}

bool domException(PrJsRealm* realm, PrStringView name) {
    return prWebIdlJsThrow(realm, name, "");
}

// A USVString argument's text (webidl/#es-USVString): the string's text, or where it holds a lone surrogate, the text
// with each one replaced, as a string of the current scope.
bool usvText(PrJsRealm* realm, PrJsValue value, PrStringView* out) {
    if (!prJsValueToString(realm, value, out))
        return false;
    PrTextBuffer scalars = {};
    PrStringView utf8 = prTextBufferUtf8FromWtf8(&scalars, *out);
    if (utf8.data != out->data)
        *out = prJsStringView(prJsString(prJsRealmHeap(realm), utf8));
    prTextBufferReset(&scalars);
    return true;
}

// A value from the binding's pool of empty values, which the caller gives back with treeRelease. A call holds one only
// while it builds or reads it, so the pool keeps as many as calls nest, and only those no larger than an ordinary call
// grows them.
PrCssValue* treeAcquire(PrCssJs* binding) {
    if (binding->treeCount != 0) {
        PrCssValue* value = binding->trees[--binding->treeCount];
        binding->trees[binding->treeCount] = nullptr;
        return value;
    }
    return prCssValueCreate();
}

void treeRelease(PrCssJs* binding, PrCssValue* value) {
    constexpr uint32_t kKeptNodes = 256;
    if (binding->treeCount == countOf(binding->trees) || prCssValueSize(value) > kKeptNodes) {
        prCssValueDestroy(value);
        return;
    }
    prCssValueClear(value);
    binding->trees[binding->treeCount++] = value;
}

PrCssJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrCssJs*>(context);
}

// Writes the type of a unit value in `unit`. Returns false for the resolution alias x, which is not a unit that a Typed
// OM value has, and for a unit that measures no base type.
bool unitType(PrCssUnit unit, PrCssNumericType* out) {
    return unit != PrCssUnit_X && prCssNumericTypeFromUnit(unit, out);
}

// Returns a new object of `hostClass` that holds `fields` and takes ownership of their strings and value. A unit
// value's type is the type of its unit, however the value is created.
PrJsValue newTyped(PrJsRealm* realm, const PrJsHostClass* hostClass, const TypedObject& fields) {
    TypedObject* object = alloc<TypedObject>();
    *object = fields;
    if (object->kind == TypedKind_Unit)
        object->hasType = unitType(object->unit, &object->type);
    return prJsObjectValue(prJsWrap(realm, hostClass, object));
}

PrJsValue newUnit(PrJsRealm* realm, double number, PrCssUnit unit) {
    return newTyped(realm, &kUnitClass, typedFields(TypedKind_Unit, unit, number));
}

PrJsValue newKeyword(PrJsRealm* realm, PrStringView text) {
    TypedObject fields = typedFields(TypedKind_Keyword);
    fields.text = prRawStringCopy(text);
    return newTyped(realm, &kKeywordClass, fields);
}

PrJsValue heldAt(const TypedObject* object, uint32_t index) {
    return index < object->held.count ? object->held.data[index].value : prJsUndefined();
}

// Adds `child` to the objects that `object` holds.
void hold(PrJsRealm* realm, PrJsValue object, PrJsValue child) {
    TypedObject* typed = typedOf(object);
    typed->held.push({});
    prJsSlotSet(prJsRealmHeap(realm), &typed->held.last(), child);
}

void setHeld(PrJsRealm* realm, TypedObject* object, uint32_t index, PrJsValue child) {
    PR_ASSERT(index < object->held.count);
    prJsSlotSet(prJsRealmHeap(realm), &object->held.data[index], child);
}

// The object that a value is, other than a numeric array, which no value converts into: a CSSStyleValue, a variable
// reference or a transform component. Throws a TypeError for anything else.
TypedObject* PR_NULLABLE styleValueOf(PrJsRealm* realm, PrJsValue value) {
    TypedObject* object = typedOf(value);
    if (object != nullptr && object->kind != TypedKind_NumericArray)
        return object;
    typeError(realm, "Expected a CSSStyleValue");
    return nullptr;
}

// Calls `visit` with each child of an object in order, with a string segment as a string, until `visit` returns false.
// A math value that takes a list holds its operands in a CSSNumericArray, whose values are its children.
template <typename Visit>
bool eachChild(const TypedObject* object, Visit visit) {
    if (object->kind == TypedKind_Matrix)
        return true;
    if (object->kind == TypedKind_Color && object->colorFunction == ColorFunction_Color) {
        PrJsObject* channels = prJsValueObject(heldAt(object, 1));
        if (!visit(heldAt(object, 0)))
            return false;
        for (uint32_t i = 0; i < prJsObservableArrayLength(channels); ++i) {
            if (!visit(prJsObservableArrayItem(channels, i)))
                return false;
        }
        return visit(heldAt(object, 2));
    }
    if (object->kind == TypedKind_Sum || object->kind == TypedKind_Product || object->kind == TypedKind_Min ||
            object->kind == TypedKind_Max) {
        const TypedObject* array = typedOf(heldAt(object, 0));
        for (uint32_t i = 0; array != nullptr && i < array->held.count; ++i) {
            if (!visit(array->held.data[i].value))
                return false;
        }
        return true;
    }
    for (uint32_t i = 0; i < object->held.count; ++i) {
        PrJsValue child = object->held.data[i].value;
        if (!prJsValueIsNull(child) && !prJsValueIsUndefined(child) && !visit(child))
            return false;
    }
    return true;
}

// The slots that hold the children of a component or a math value, which are never null, and their count. A math value
// that takes a list holds its operands in a CSSNumericArray.
const PrJsSlot* childSlots(const TypedObject* object, uint32_t* count) {
    if (object->kind == TypedKind_Sum || object->kind == TypedKind_Product || object->kind == TypedKind_Min ||
            object->kind == TypedKind_Max)
        object = typedOf(heldAt(object, 0));
    *count = object->held.count;
    return object->held.data;
}

// ---------------------------------------------------------------------------------------------------------------------
// Values

// Throws the error for a status from building a value: a RangeError for a value that is too deep, such as a
// self-containing value, and a TypeError for one that no value can represent.
bool built(PrJsRealm* realm, PrStatus status) {
    if (status == PrStatus_OutOfRange)
        return rangeError(realm, "The value is nested too deeply");
    if (status != PrStatus_Ok)
        return typeError(realm, "Invalid value");
    return true;
}

bool addNode(PrJsRealm* realm, PrCssValue* out, const PrCssValueFields& fields) {
    return built(realm, prCssValueAdd(out, &fields));
}

bool openNode(PrJsRealm* realm, PrCssValue* out, const PrCssValueFields& fields) {
    return built(realm, prCssValueOpen(out, &fields));
}

bool closeNode(PrJsRealm* realm, PrCssValue* out) {
    return built(realm, prCssValueClose(out));
}

// Returns the node of a numeric value of `number` in `unit`.
PrCssValueFields numericFields(double number, PrCssUnit unit) {
    PrCssValueFields fields = {};
    if (unit == PrCssUnit_Number)
        fields.kind = PrCssValueKind_Number;
    else if (unit == PrCssUnit_Percent)
        fields.kind = PrCssValueKind_Percentage;
    else
        fields.kind = PrCssValueKind_Dimension;
    fields.number.value = number;
    fields.number.unit = unit;
    return fields;
}

PrCssValueFields keywordFields(PrCssKeyword keyword) {
    PrCssValueFields fields = {};
    fields.kind = PrCssValueKind_Keyword;
    fields.keyword = keyword;
    return fields;
}

PrCssValueFields functionFields(PrCssKeyword name) {
    PrCssValueFields fields = {};
    fields.kind = PrCssValueKind_Function;
    fields.keyword = name;
    return fields;
}

PrCssValueFields literalFields(char character) {
    PrCssValueFields fields = {};
    fields.kind = PrCssValueKind_Literal;
    fields.literal = uint8_t(character);
    return fields;
}

// Returns the node of a keyword value: the keyword that its value names, or an ident if it names none.
PrCssValueFields identFields(PrStringView text) {
    PrCssKeyword keyword = prCssKeywordFromText(text);
    if (keyword != PrCssKeyword_Unknown)
        return keywordFields(keyword);
    PrCssValueFields fields = {};
    fields.kind = PrCssValueKind_Ident;
    fields.text = text;
    return fields;
}

// ---------------------------------------------------------------------------------------------------------------------
// Types (css-typed-om-1/#numeric-typing)

// Returns true if a type's only nonzero entry is `base` to the first power or, for PrCssNumericBaseType_Count, if it
// has no nonzero entry. There is no percent hint, except `hint` if `hint` is allowed.
bool typeIs(const PrCssNumericType& type, uint32_t base, bool hint = false) {
    for (uint32_t i = 0; i < PrCssNumericBaseType_Count; ++i) {
        if (type.exponents[i] != (i == base ? 1 : 0))
            return false;
    }
    return !type.hasPercentHint || (hint && type.percentHint == PrCssNumericBaseType(base));
}

// The information about an object that is needed to check its parent (css-typed-om-1/#cssstylevalue-match-a-grammar):
// its kind, its type if it is a numeric value with one, and a keyword's value.
struct Summary {
    TypedKind kind;
    bool string;              // a string segment
    bool hasType;
    PrCssNumericType type;
    PrStringView keyword;
};

bool matchesType(const Summary& value, uint32_t base, bool hint = false) {
    return value.hasType && typeIs(value.type, base, hint);
}

bool matchesLength(const Summary& value) {
    return matchesType(value, PrCssNumericBaseType_Length);
}

bool matchesLengthPercentage(const Summary& value) {
    return matchesType(value, PrCssNumericBaseType_Length, true) || matchesType(value, PrCssNumericBaseType_Percent);
}

bool matchesNumber(const Summary& value) {
    return matchesType(value, PrCssNumericBaseType_Count);
}

bool matchesAngle(const Summary& value) {
    return matchesType(value, PrCssNumericBaseType_Angle);
}

bool matchesPercentage(const Summary& value) {
    return matchesType(value, PrCssNumericBaseType_Percent);
}

// Returns true if a channel of `type` accepts the value (css-typed-om-1/#rectify-a-csscolorrgbcomp and the steps after
// it). A hue accepts any keyword, although css-typed-om-1/#rectify-a-csscolorangle accepts none alone.
bool channelValid(const Summary& value, ChannelType type) {
    if (value.kind == TypedKind_Keyword && !value.string)
        return type == ChannelType_Angle || prAsciiEqualsFold(value.keyword, "none");
    switch (type) {
        case ChannelType_RgbComp:
            return matchesNumber(value) || matchesPercentage(value);
        case ChannelType_Percent:
            return matchesPercentage(value);
        case ChannelType_Number:
            return matchesNumber(value);
        default:
            return matchesAngle(value);
    }
}

// Writes the summary of a child, with its keyword's view pointing into the object. Returns false, with a TypeError
// thrown, for a value that is not a Typed OM object.
bool summaryOf(PrJsRealm* realm, PrJsValue value, Summary* out) {
    *out = Summary{};
    if (prJsValueIsString(value)) {
        out->string = true;
        return true;
    }
    const TypedObject* object = typedOf(value);
    if (object == nullptr)
        return typeError(realm, "Expected a CSSStyleValue");
    out->kind = object->kind;
    out->hasType = object->hasType;
    out->type = object->type;
    if (object->kind == TypedKind_Keyword)
        out->keyword = prRawStringView(&object->text);
    return true;
}

// Writes the type of a math value of `kind` over operands with the types of `children`
// (css-typed-om-1/#cssnumericvalue-type).
bool mathType(TypedKind kind, const Summary* children, uint32_t count, PrCssNumericType* out) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!children[i].hasType)
            return false;
    }
    switch (kind) {
        case TypedKind_Negate:
            *out = children[0].type;
            return true;
        case TypedKind_Invert:
            *out = prCssNumericTypeInvert(&children[0].type);
            return true;
        case TypedKind_Product:
            *out = children[0].type;
            for (uint32_t i = 1; i < count; ++i) {
                if (!prCssNumericTypeMultiply(out, &children[i].type, out))
                    return false;
            }
            return true;
        default:
            *out = children[0].type;
            for (uint32_t i = 1; i < count; ++i) {
                if (!prCssNumericTypeAdd(out, &children[i].type, out))
                    return false;
            }
            return true;
    }
}

// Returns true if an object of `fields`, over children with the given summaries, is allowed by its interface's
// constructor and setters. For example, the operands of a math value must be numeric values whose types add or
// multiply, a translation's arguments must be lengths and percentages, and a rotation's angle must be an angle. Throws
// a TypeError if not, or a SyntaxError for a color value's channel that its type does not accept. Writes the object's
// type if it has one.
bool childrenValid(PrJsRealm* realm, const TypedObject& fields, const Summary* children, uint32_t count, bool* hasType,
        PrCssNumericType* type) {
    *hasType = false;
    auto numeric = [&](uint32_t first) {
        for (uint32_t i = first; i < count; ++i) {
            if (children[i].string || !isNumeric(children[i].kind))
                return false;
        }
        return true;
    };
    bool ok = true;
    switch (fields.kind) {
        case TypedKind_Keyword:
            ok = prRawStringView(&fields.text).size != 0;
            break;
        case TypedKind_VariableReference:
            ok = prStringStartsWith(prRawStringView(&fields.text), "--") &&
                (count == 0 || (!children[0].string && children[0].kind == TypedKind_Unparsed));
            break;
        case TypedKind_Unparsed:
            for (uint32_t i = 0; ok && i < count; ++i)
                ok = children[i].string || children[i].kind == TypedKind_VariableReference;
            break;
        case TypedKind_Unit:
            ok = unitType(fields.unit, type);
            *hasType = ok;
            break;
        case TypedKind_Sum:
        case TypedKind_Product:
        case TypedKind_Min:
        case TypedKind_Max:
        case TypedKind_Negate:
        case TypedKind_Invert:
        case TypedKind_Clamp: {
            bool single = fields.kind == TypedKind_Negate || fields.kind == TypedKind_Invert;
            uint32_t wanted = fields.kind == TypedKind_Clamp ? 3 : single ? 1 : 0;
            ok = count != 0 && (wanted == 0 || count == wanted) && numeric(0) && mathType(fields.kind, children, count, type);
            *hasType = ok;
            break;
        }
        case TypedKind_Transform:
            for (uint32_t i = 0; ok && i < count; ++i)
                ok = !children[i].string && isComponent(children[i].kind);
            break;
        case TypedKind_Translate:
            ok = count == 3 && numeric(0) && matchesLengthPercentage(children[0]) &&
                matchesLengthPercentage(children[1]) && matchesLength(children[2]);
            break;
        case TypedKind_Rotate:
            ok = count == 4 && numeric(0);
            for (uint32_t i = 0; ok && i < 4; ++i)
                ok = i < 3 ? matchesNumber(children[i]) : matchesAngle(children[i]);
            break;
        case TypedKind_Scale:
            ok = count == 3 && numeric(0);
            for (uint32_t i = 0; ok && i < count; ++i)
                ok = matchesNumber(children[i]);
            break;
        case TypedKind_Skew:
        case TypedKind_SkewX:
        case TypedKind_SkewY:
            ok = count == (fields.kind == TypedKind_Skew ? 2u : 1u) && numeric(0);
            for (uint32_t i = 0; ok && i < count; ++i)
                ok = matchesAngle(children[i]);
            break;
        case TypedKind_Perspective:
            ok = count == 1 && !children[0].string && (matchesLength(children[0]) ||
                (children[0].kind == TypedKind_Keyword && prAsciiEqualsFold(children[0].keyword, "none")));
            break;
        case TypedKind_Color: {
            // A color() value's color space is not a channel.
            bool function = fields.colorFunction == ColorFunction_Color;
            uint32_t first = function ? 1 : 0;
            ok = function ? count >= 2 && !children[0].string && children[0].kind == TypedKind_Keyword : count == 4;
            for (uint32_t i = first; ok && i < count; ++i) {
                ok = !children[i].string && (isNumeric(children[i].kind) || children[i].kind == TypedKind_Keyword);
                if (ok && !channelValid(children[i], channelType(fields.colorFunction, i - first)))
                    return domException(realm, "SyntaxError");
            }
            break;
        }
        default:
            break;
    }
    return ok || typeError(realm, "Invalid value");
}

// Returns true if the object is allowed by its constructor and setters, and throws a TypeError if not. Its children
// were checked when they were created, and a numeric child's type does not change, so the check looks only at the
// children, and keeps the object's own type for its parent.
bool valid(PrJsRealm* realm, TypedObject* object) {
    RawArray<Summary> children;
    bool ok = eachChild(object, [&](PrJsValue child) {
        Summary summary;
        bool read = summaryOf(realm, child, &summary);
        if (read)
            children.push(summary);
        return read;
    });
    bool hasType = false;
    PrCssNumericType type = {};
    ok = ok && childrenValid(realm, *object, children.data, children.count, &hasType, &type);
    children.reset();
    if (!ok)
        return false;
    object->hasType = hasType;
    object->type = type;
    return true;
}

// Writes a new object of `hostClass` that holds `fields` and `children`, if its constructor allows it.
bool construct(PrJsRealm* realm, const PrJsHostClass* hostClass, const TypedObject& fields,
        const PrJsValue* PR_NULLABLE children, uint32_t count, PrJsValue* out) {
    PrJsValue object = newTyped(realm, hostClass, fields);
    for (uint32_t i = 0; i < count; ++i)
        hold(realm, object, children[i]);
    if (!valid(realm, typedOf(object)))
        return false;
    *out = object;
    return true;
}

// Writes a new math value of `kind` over `operands`. For a kind that takes a list, the operands are in a
// CSSNumericArray.
bool newMath(PrJsRealm* realm, TypedKind kind, const PrJsValue* operands, uint32_t count, PrJsValue* out) {
    if (kind != TypedKind_Sum && kind != TypedKind_Product && kind != TypedKind_Min && kind != TypedKind_Max)
        return construct(realm, kKindClasses[kind], typedFields(kind), operands, count, out);
    PrJsValue array = newTyped(realm, &kNumericArrayClass, typedFields(TypedKind_NumericArray));
    for (uint32_t i = 0; i < count; ++i)
        hold(realm, array, operands[i]);
    return construct(realm, kKindClasses[kind], typedFields(kind), &array, 1, out);
}

// How an argument is converted into an object: a number becomes a CSSUnitValue
// (css-typed-om-1/#rectify-a-numberish-value), and a string becomes a CSSKeywordValue
// (css-typed-om-1/#rectify-a-keywordish-value).
enum {
    Rectify_None,
    Rectify_Numberish,
    Rectify_Keywordish,
};
typedef uint8_t Rectify;

// Writes the object that an argument stands for.
bool rectified(PrJsRealm* realm, PrJsValue value, Rectify rectify, PrJsValue* out) {
    if (rectify == Rectify_Numberish && prJsValueIsNumber(value)) {
        *out = newUnit(realm, prJsValueNumber(value), PrCssUnit_Number);
        return true;
    }
    if (rectify == Rectify_Keywordish && prJsValueIsString(value)) {
        PrStringView text = {};
        if (!usvText(realm, value, &text))
            return false;
        *out = newKeyword(realm, text);
        return true;
    }
    if (styleValueOf(realm, value) == nullptr)
        return false;
    *out = value;
    return true;
}

// The IDL type that a color value's channel argument converts to before it is rectified.
enum {
    ColorIdl_Channel,     // (CSSNumberish or CSSKeywordish), as CSSColorRGBComp and the types after it are
    ColorIdl_Numberish,   // CSSNumberish
    ColorIdl_Numeric,     // CSSNumericValue
};
typedef uint8_t ColorIdl;

// The IDL type that a channel of `function` at `index` converts to. CSSHWB takes a CSSNumericValue for its hue and a
// CSSNumberish for the rest, and CSSColor a CSSNumberish for its alpha.
ColorIdl colorIdl(ColorFunction function, uint32_t index, bool alpha) {
    if (function == ColorFunction_Hwb)
        return index == 0 ? ColorIdl_Numeric : ColorIdl_Numberish;
    return function == ColorFunction_Color && alpha ? ColorIdl_Numberish : ColorIdl_Channel;
}

// Writes an argument converted to `idl` (webidl/#js-union). A number is rectified in the form that a channel of `type`
// takes: a fraction as a percentage, a number, or degrees.
bool colorConvert(PrJsRealm* realm, PrJsValue value, ChannelType type, ColorIdl idl, PrJsValue* out) {
    if (prJsValueHandle(value, &kNumericClass) != nullptr ||
            (idl == ColorIdl_Channel && prJsValueHandle(value, &kKeywordClass) != nullptr)) {
        *out = value;
        return true;
    }
    if (idl == ColorIdl_Numeric)
        return typeError(realm, "Expected a CSSNumericValue");
    if (idl == ColorIdl_Numberish || prJsValueIsNumber(value)) {
        double number = 0;
        if (!prJsValueToNumber(realm, value, &number))
            return false;
        if (!prF64IsFinite(number))
            return typeError(realm, "The value is not finite");
        switch (type) {
            case ChannelType_Number:
                *out = newUnit(realm, number, PrCssUnit_Number);
                return true;
            case ChannelType_Angle:
                *out = newUnit(realm, number, PrCssUnit_Deg);
                return true;
            default:
                *out = newUnit(realm, number * 100, PrCssUnit_Percent);
                return true;
        }
    }
    PrStringView text = {};
    if (!usvText(realm, value, &text))
        return false;
    *out = newKeyword(realm, text);
    return true;
}

// css-typed-om-1/#rectify-a-csscolorrgbcomp and the steps after it, for a converted argument. Throws a SyntaxError for
// a value that the channel does not accept.
bool colorRectify(PrJsRealm* realm, PrJsValue value, ChannelType type) {
    Summary summary;
    if (!summaryOf(realm, value, &summary))
        return false;
    return channelValid(summary, type) || domException(realm, "SyntaxError");
}

// Writes a channel argument for a channel of `type` as its object.
bool colorChannel(PrJsRealm* realm, PrJsValue value, ChannelType type, ColorIdl idl, PrJsValue* out) {
    return colorConvert(realm, value, type, idl, out) && colorRectify(realm, *out, type);
}

// The convert hook of a CSSColor's channels, whose setter rectifies each value that is set
// (css-typed-om-1/#dom-csscolor-channels).
bool channelsConvert(PrJsRealm* realm, PrJsValue owner, PrJsValue value, PrJsValue* out) {
    (void)owner;
    return colorChannel(realm, value, ChannelType_Percent, ColorIdl_Channel, out);
}

constexpr PrJsObservableArrayHooks kChannelsHooks = {.convert = channelsConvert};

// Writes a new CSSColor of the color space `space`, the channels `channels` and the alpha `alpha`, if its constructor
// allows it. The color holds its channels in an observable array, which it owns.
bool newColor(PrJsRealm* realm, PrJsValue space, const PrJsValue* PR_NULLABLE channels, uint32_t count, PrJsValue alpha,
        PrJsValue* out) {
    TypedObject fields = typedFields(TypedKind_Color);
    fields.colorFunction = ColorFunction_Color;
    PrJsValue color = newTyped(realm, &kColorClass, fields);
    PrJsObject* array = prJsObjectCreateObservableArray(realm, color, &kChannelsHooks);
    PrJsObject* items = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < count; ++i)
        prJsArrayPush(items, channels[i]);
    hold(realm, color, space);
    hold(realm, color, prJsObjectValue(array));
    hold(realm, color, alpha);
    if (!prJsObservableArraySet(realm, array, prJsObjectValue(items)) || !valid(realm, typedOf(color)))
        return false;
    *out = color;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Objects to values
//
// A unit value becomes a Number, a Percentage or a Dimension. A math value becomes a Math over its calculation, whose
// operands are the nodes of its tree. A transform component becomes the function it is written as. A style value
// becomes the trees it holds.

// Appends a numeric value as a node of a calculation tree: a Calc node over its operands, a min(), max() or clamp()
// over its arguments, or a numeric value.
bool flattenCalculation(PrJsRealm* realm, PrJsValue value, PrCssValue* out) {
    const TypedObject* object = typedOf(value);
    if (object == nullptr || !isNumeric(object->kind))
        return typeError(realm, "Expected a CSSNumericValue");
    if (object->kind == TypedKind_Unit)
        return addNode(realm, out, numericFields(object->number, object->unit));
    bool function = object->kind == TypedKind_Min || object->kind == TypedKind_Max || object->kind == TypedKind_Clamp;
    PrCssValueFields fields = {};
    if (function) {
        PrCssKeyword name = PrCssKeyword_Clamp;
        if (object->kind == TypedKind_Min)
            name = PrCssKeyword_Min;
        else if (object->kind == TypedKind_Max)
            name = PrCssKeyword_Max;
        fields = functionFields(name);
    } else {
        fields.kind = PrCssValueKind_Calc;
        if (object->kind == TypedKind_Sum)
            fields.calc = PrCssCalc_Sum;
        else if (object->kind == TypedKind_Product)
            fields.calc = PrCssCalc_Product;
        else if (object->kind == TypedKind_Negate)
            fields.calc = PrCssCalc_Negate;
        else
            fields.calc = PrCssCalc_Invert;
    }
    if (!openNode(realm, out, fields))
        return false;
    bool first = true;
    bool ok = eachChild(object, [&](PrJsValue child) {
        if (function && !first && !addNode(realm, out, literalFields(',')))
            return false;
        first = false;
        return flattenCalculation(realm, child, out);
    });
    return ok && closeNode(realm, out);
}

// Appends a numeric value as a value: a unit value alone or, for a math value, a Math over its tree.
bool flattenNumeric(PrJsRealm* realm, PrJsValue value, PrCssValue* out) {
    const TypedObject* object = typedOf(value);
    if (object == nullptr || object->kind == TypedKind_Unit || !isNumeric(object->kind))
        return flattenCalculation(realm, value, out);
    PrCssValueFields math = {};
    math.kind = PrCssValueKind_Math;
    return openNode(realm, out, math) && flattenCalculation(realm, value, out) && closeNode(realm, out);
}

// Appends a component's argument, which is a numeric value or a keyword.
bool flattenArgument(PrJsRealm* realm, PrJsValue value, PrCssValue* out) {
    const TypedObject* object = typedOf(value);
    if (object != nullptr && object->kind == TypedKind_Keyword)
        return addNode(realm, out, identFields(prRawStringView(&object->text)));
    return flattenNumeric(realm, value, out);
}

// Appends the function `name` over `count` of `children` starting at `first`, with a ',' between each pair.
bool flattenFunction(PrJsRealm* realm, PrCssKeyword name, const PrJsSlot* children, uint32_t first, uint32_t count,
        PrCssValue* out) {
    if (!openNode(realm, out, functionFields(name)))
        return false;
    for (uint32_t i = first; i < first + count; ++i) {
        if (i != first && !addNode(realm, out, literalFields(',')))
            return false;
        if (!flattenArgument(realm, children[i].value, out))
            return false;
    }
    return closeNode(realm, out);
}

// Appends a transform component as the function that it is written as (css-typed-om-1/#transformvalue-serialization).
bool flattenComponent(PrJsRealm* realm, PrJsValue value, PrCssValue* out) {
    const TypedObject* object = typedOf(value);
    if (object == nullptr || !isComponent(object->kind))
        return typeError(realm, "Expected a CSSTransformComponent");
    bool flat = object->is2D;
    if (object->kind == TypedKind_Matrix) {
        const PrDomMatrix* matrix = prDomJsMatrixFromValue(heldAt(object, 0), false);
        constexpr uint32_t k2D[] = {0, 1, 4, 5, 12, 13};
        bool ok = openNode(realm, out, functionFields(flat ? PrCssKeyword_Matrix : PrCssKeyword_Matrix3d));
        for (uint32_t i = 0; ok && i < (flat ? 6u : 16u); ++i) {
            ok = (i == 0 || addNode(realm, out, literalFields(','))) &&
                addNode(realm, out, numericFields(matrix->m[flat ? k2D[i] : i], PrCssUnit_Number));
        }
        return ok && closeNode(realm, out);
    }
    uint32_t childCount = 0;
    const PrJsSlot* children = childSlots(object, &childCount);
    switch (object->kind) {
        case TypedKind_Translate:
            return flattenFunction(realm, flat ? PrCssKeyword_Translate : PrCssKeyword_Translate3d, children, 0,
                flat ? 2 : 3, out);
        case TypedKind_Rotate:
            return flattenFunction(realm, flat ? PrCssKeyword_Rotate : PrCssKeyword_Rotate3d, children, flat ? 3 : 0,
                flat ? 1 : 4, out);
        case TypedKind_Scale:
            return flattenFunction(realm, flat ? PrCssKeyword_Scale : PrCssKeyword_Scale3d, children, 0, flat ? 2 : 3, out);
        case TypedKind_Skew:
            return flattenFunction(realm, PrCssKeyword_Skew, children, 0, 2, out);
        case TypedKind_SkewX:
            return flattenFunction(realm, PrCssKeyword_Skewx, children, 0, 1, out);
        case TypedKind_SkewY:
            return flattenFunction(realm, PrCssKeyword_Skewy, children, 0, 1, out);
        default:
            return flattenFunction(realm, PrCssKeyword_Perspective, children, 0, 1, out);
    }
}

// Writes the color space that a CSSColor names. Returns false if it names none.
bool colorSpaceOf(PrStringView name, PrColorSpace* out) {
    for (PrColorSpace space = 0; space < PrColorSpace_Count; ++space) {
        if (prAsciiEqualsFold(name, prColorSpaceName(space))) {
            *out = space;
            return true;
        }
    }
    return false;
}

// The children of an object, which the object keeps alive (eachChild).
void childrenOf(const TypedObject* object, RawArray<PrJsValue>* out) {
    eachChild(object, [&](PrJsValue child) {
        out->push(child);
        return true;
    });
}

// Appends a color value as its Color.
bool flattenColor(PrJsRealm* realm, const TypedObject* object, PrCssValue* out) {
    RawArray<PrJsValue> children{};
    childrenOf(object, &children);
    PrCssValueFields color = {};
    color.kind = PrCssValueKind_Color;
    uint32_t first = 0;
    bool ok = true;
    switch (object->colorFunction) {
        case ColorFunction_Rgb:
            color.color.space = PrColorSpace_Srgb;
            color.color.legacy = true;
            break;
        case ColorFunction_Hsl:
            color.color.space = PrColorSpace_Hsl;
            break;
        case ColorFunction_Hwb:
            color.color.space = PrColorSpace_Hwb;
            break;
        case ColorFunction_Lab:
            color.color.space = PrColorSpace_Lab;
            break;
        case ColorFunction_Lch:
            color.color.space = PrColorSpace_Lch;
            break;
        case ColorFunction_Oklab:
            color.color.space = PrColorSpace_Oklab;
            break;
        case ColorFunction_Oklch:
            color.color.space = PrColorSpace_Oklch;
            break;
        default: {
            const TypedObject* space = typedOf(children.data[0]);
            ok = colorSpaceOf(prRawStringView(&space->text), &color.color.space) || typeError(realm, "Not a color space");
            first = 1;
            break;
        }
    }
    ok = ok && openNode(realm, out, color);
    for (uint32_t i = first; ok && i < children.count; ++i)
        ok = flattenArgument(realm, children.data[i], out);
    ok = ok && closeNode(realm, out);
    children.reset();
    return ok;
}

// Appends the text of an object (css-typed-om-1/#stylevalue-serialization).
bool serializeValue(PrCssJs* binding, PrJsValue value, PrTextBuffer* out);

// Appends a style value as its trees: the trees that it holds, or what its interface serializes it as. Returns false,
// with the exception thrown, for a value that no PrCssValue can represent.
bool flattenStyle(PrCssJs* binding, PrJsValue value, PrCssValue* out) {
    PrJsRealm* realm = binding->realm;
    const TypedObject* object = styleValueOf(realm, value);
    if (object == nullptr)
        return false;
    switch (object->kind) {
        case TypedKind_Style:
        case TypedKind_Image:
            for (uint32_t tree = 0; tree < prCssValueSize(object->value); tree = prCssValueNext(object->value, tree)) {
                if (!built(realm, prCssValueAddTree(out, object->value, tree)))
                    return false;
            }
            return true;
        case TypedKind_Keyword:
            return addNode(realm, out, identFields(prRawStringView(&object->text)));
        case TypedKind_Unparsed: {
            PrTextBuffer text = {};
            bool ok = serializeValue(binding, value, &text);
            PrCssValueFields tokens = {};
            tokens.kind = PrCssValueKind_Tokens;
            tokens.text = prTextBufferView(&text);
            ok = ok && addNode(realm, out, tokens);
            prTextBufferReset(&text);
            return ok;
        }
        case TypedKind_Transform:
            return eachChild(object, [&](PrJsValue child) { return flattenComponent(realm, child, out); });
        case TypedKind_Color:
            return flattenColor(realm, object, out);
        default:
            if (isComponent(object->kind))
                return flattenComponent(realm, value, out);
            if (isNumeric(object->kind))
                return flattenNumeric(realm, value, out);
            return typeError(realm, "Invalid value");
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Serialization (css-typed-om-1/#stylevalue-serialization)

// The state of the serializer: the output, the value used to write numbers, and the current depth.
struct Serializer {
    PrCssJs* binding;
    PrJsRealm* realm;
    PrTextBuffer* out;
    PrCssValue* scratch;
    uint32_t depth;
};

bool serializeTree(Serializer* s, PrJsValue value, bool nested, bool parenless);

// Appends the trees of `value` from `first` up to `end`, in the way that a declaration's value is written.
void appendValue(PrTextBuffer* out, const PrCssValue* value, uint32_t first, uint32_t end) {
    PrRawString text = prCssValueSerialize(value, first, end);
    prTextBufferAppend(out, prRawStringView(&text));
    prRawStringReset(&text);
}

void serializeNumber(Serializer* s, double number) {
    prCssValueClear(s->scratch);
    PrCssValueFields fields = numericFields(number, PrCssUnit_Number);
    prCssValueAdd(s->scratch, &fields);
    appendValue(s->out, s->scratch, 0, 1);
}

void serializeUnit(Serializer* s, const TypedObject* object) {
    serializeNumber(s, object->number);
    if (object->unit == PrCssUnit_Percent)
        prTextBufferAppendChar(s->out, '%');
    else if (object->unit != PrCssUnit_Number)
        prTextBufferAppend(s->out, prCssUnitName(object->unit));
}

// css-typed-om-1/#calc-serialization
bool serializeMath(Serializer* s, const TypedObject* object, bool nested, bool parenless) {
    TypedKind kind = object->kind;
    uint32_t childCount = 0;
    const PrJsSlot* children = childSlots(object, &childCount);
    if (kind == TypedKind_Min || kind == TypedKind_Max || kind == TypedKind_Clamp) {
        prTextBufferAppend(s->out, kind == TypedKind_Min ? "min(" : kind == TypedKind_Max ? "max(" : "clamp(");
        for (uint32_t i = 0; i < childCount; ++i) {
            if (i != 0)
                prTextBufferAppend(s->out, ", ");
            if (!serializeTree(s, children[i].value, false, true))
                return false;
        }
        prTextBufferAppendChar(s->out, ')');
        return true;
    }
    if (!parenless)
        prTextBufferAppend(s->out, nested ? "(" : "calc(");
    bool ok = true;
    switch (kind) {
        case TypedKind_Sum:
        case TypedKind_Product: {
            bool sum = kind == TypedKind_Sum;
            TypedKind inverse = sum ? TypedKind_Negate : TypedKind_Invert;
            for (uint32_t i = 0; ok && i < childCount; ++i) {
                PrJsValue child = children[i].value;
                const TypedObject* operand = typedOf(child);
                if (i == 0) {
                    ok = serializeTree(s, child, true, false);
                } else if (operand->kind == inverse) {
                    prTextBufferAppend(s->out, sum ? " - " : " / ");
                    ok = serializeTree(s, heldAt(operand, 0), true, false);
                } else {
                    prTextBufferAppend(s->out, sum ? " + " : " * ");
                    ok = serializeTree(s, child, true, false);
                }
            }
            break;
        }
        case TypedKind_Negate:
            prTextBufferAppendChar(s->out, '-');
            ok = serializeTree(s, children[0].value, true, false);
            break;
        default:
            prTextBufferAppend(s->out, "1 / ");
            ok = serializeTree(s, children[0].value, true, false);
            break;
    }
    if (ok && !parenless)
        prTextBufferAppendChar(s->out, ')');
    return ok;
}

// Returns true if two numeric values are equal (css-typed-om-1/#equal-numeric-value).
bool numericEquals(PrCssJs* binding, PrJsValue a, PrJsValue b) {
    PrJsRealm* realm = binding->realm;
    PrCssValue* x = treeAcquire(binding);
    PrCssValue* y = treeAcquire(binding);
    bool flattened = flattenNumeric(realm, a, x) && flattenNumeric(realm, b, y);
    if (!flattened)
        prJsExceptionTake(prJsRealmHeap(realm));
    bool equal = flattened && prCssValueEquals(x, 0, y, 0);
    treeRelease(binding, y);
    treeRelease(binding, x);
    return equal;
}

// Serializes `count` arguments of a transform component, starting at `first`, in the form that the function `name`
// takes them.
bool serializeArguments(Serializer* s, const TypedObject* object, const PrJsSlot* children, PrStringView name,
        uint32_t first, uint32_t count) {
    prTextBufferAppend(s->out, name);
    for (uint32_t i = first; i < first + count; ++i) {
        if (i != first)
            prTextBufferAppend(s->out, ", ");
        PrJsValue argument = children[i].value;
        const TypedObject* at = typedOf(argument);
        // A negative perspective is out of range, so a calculation clamps it.
        bool clamp = object->kind == TypedKind_Perspective && at->kind == TypedKind_Unit && at->number < 0;
        if (clamp)
            prTextBufferAppend(s->out, "calc(");
        if (!serializeTree(s, argument, false, false))
            return false;
        if (clamp)
            prTextBufferAppendChar(s->out, ')');
    }
    prTextBufferAppendChar(s->out, ')');
    return true;
}

bool serializeComponent(Serializer* s, const TypedObject* object) {
    bool flat = object->is2D;
    if (object->kind == TypedKind_Matrix) {
        PrDomMatrix copy = *prDomJsMatrixFromValue(heldAt(object, 0), false);
        copy.is2D = flat;
        PrRawString text = {};
        // A matrix with an element that is not finite has no serialization
        // (geometry-1/#dommatrixreadonly-stringification-behavior).
        if (prCssMatrixToString(&copy, &text) != PrStatus_Ok)
            return domException(s->realm, "InvalidStateError");
        prTextBufferAppend(s->out, prRawStringView(&text));
        prRawStringReset(&text);
        return true;
    }
    uint32_t childCount = 0;
    const PrJsSlot* children = childSlots(object, &childCount);
    switch (object->kind) {
        case TypedKind_Translate:
            return serializeArguments(s, object, children, flat ? "translate(" : "translate3d(", 0, flat ? 2 : 3);
        case TypedKind_Rotate:
            return serializeArguments(s, object, children, flat ? "rotate(" : "rotate3d(", flat ? 3 : 0, flat ? 1 : 4);
        case TypedKind_Scale: {
            bool same = flat && numericEquals(s->binding, children[0].value, children[1].value);
            return serializeArguments(s, object, children, flat ? "scale(" : "scale3d(", 0, flat ? (same ? 1 : 2) : 3);
        }
        case TypedKind_Skew: {
            const TypedObject* ay = typedOf(children[1].value);
            bool zero = ay->kind == TypedKind_Unit && ay->number == 0;
            return serializeArguments(s, object, children, "skew(", 0, zero ? 1 : 2);
        }
        case TypedKind_SkewX:
            return serializeArguments(s, object, children, "skewX(", 0, 1);
        case TypedKind_SkewY:
            return serializeArguments(s, object, children, "skewY(", 0, 1);
        default:
            return serializeArguments(s, object, children, "perspective(", 0, 1);
    }
}

bool serializeSegments(Serializer* s, const TypedObject* object) {
    return eachChild(object, [&](PrJsValue child) {
        if (!prJsValueIsString(child))
            return serializeTree(s, child, false, false);
        PrStringView text = {};
        if (!usvText(s->realm, child, &text))
            return false;
        prTextBufferAppend(s->out, text);
        return true;
    });
}

// A color value as its function, with its alpha unless it is 100%.
bool serializeColor(Serializer* s, const TypedObject* object) {
    RawArray<PrJsValue> children{};
    childrenOf(object, &children);
    prTextBufferAppend(s->out, kColorFunctionNames[object->colorFunction]);
    prTextBufferAppendChar(s->out, '(');
    uint32_t first = 0;
    bool ok = true;
    if (object->colorFunction == ColorFunction_Color) {
        ok = serializeTree(s, children.data[0], false, false);
        prTextBufferAppendChar(s->out, ' ');
        first = 1;
    }
    uint32_t alpha = children.count - 1;
    for (uint32_t i = first; ok && i < alpha; ++i) {
        if (i != first)
            prTextBufferAppendChar(s->out, ' ');
        ok = serializeTree(s, children.data[i], false, false);
    }
    const TypedObject* at = typedOf(children.data[alpha]);
    if (ok && !(at->kind == TypedKind_Unit && at->unit == PrCssUnit_Percent && at->number == 100.0)) {
        prTextBufferAppend(s->out, " / ");
        ok = serializeTree(s, children.data[alpha], false, false);
    }
    prTextBufferAppendChar(s->out, ')');
    children.reset();
    return ok;
}

bool serializeObject(Serializer* s, PrJsValue value, bool nested, bool parenless) {
    const TypedObject* object = typedOf(value);
    switch (object->kind) {
        case TypedKind_Style:
        case TypedKind_Image:
            appendValue(s->out, object->value, 0, prCssValueSize(object->value));
            return true;
        case TypedKind_Keyword:
            prTextBufferAppend(s->out, prRawStringView(&object->text));
            return true;
        case TypedKind_Unparsed:
            return serializeSegments(s, object);
        case TypedKind_VariableReference: {
            // Only a comma is written before the fallback. The fallback holds the whitespace after the comma that it
            // was reified from, although css-typed-om-1/#unparsedvalue-serialization writes a comma and a space.
            prTextBufferAppend(s->out, "var(");
            prTextBufferAppend(s->out, prRawStringView(&object->text));
            PrJsValue fallback = heldAt(object, 0);
            bool ok = true;
            if (!prJsValueIsNull(fallback) && !prJsValueIsUndefined(fallback)) {
                prTextBufferAppendChar(s->out, ',');
                ok = serializeTree(s, fallback, false, false);
            }
            prTextBufferAppendChar(s->out, ')');
            return ok;
        }
        case TypedKind_Unit:
            serializeUnit(s, object);
            return true;
        case TypedKind_Transform: {
            bool first = true;
            return eachChild(object, [&](PrJsValue child) {
                if (!first)
                    prTextBufferAppendChar(s->out, ' ');
                first = false;
                return serializeComponent(s, typedOf(child));
            });
        }
        case TypedKind_Color:
            return serializeColor(s, object);
        default:
            if (isNumeric(object->kind))
                return serializeMath(s, object, nested, parenless);
            return serializeComponent(s, object);
    }
}

// Serializes a value that is no deeper than a PrCssValue may be, into no more text than a string may hold. A
// self-containing value exceeds that depth, and a value that holds a value more than once may double its text at each
// level. Throws a RangeError for either.
bool serializeTree(Serializer* s, PrJsValue value, bool nested, bool parenless) {
    if (s->depth == kPrCssValueMaxDepth)
        return rangeError(s->realm, "The value is nested too deeply");
    ++s->depth;
    bool ok = serializeObject(s, value, nested, parenless);
    --s->depth;
    if (ok && s->out->size > prJsHeapLimits(prJsRealmHeap(s->realm)).maxStringLength)
        return rangeError(s->realm, "The value's text is too long");
    return ok;
}

bool serializeValue(PrCssJs* binding, PrJsValue value, PrTextBuffer* out) {
    PrCssValue* scratch = treeAcquire(binding);
    Serializer s = {binding, binding->realm, out, scratch, 0};
    bool ok = serializeTree(&s, value, false, false);
    treeRelease(binding, scratch);
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Values to objects (css-typed-om-1/#reify-stylevalue)
//
// A reifier writes undefined for a value that its interface does not describe. The value then falls through to the
// reifier for an interface that does.

// The maximum nesting depth of a reference's fallback. Beyond it, the reference is kept as text in a string segment.
constexpr uint32_t kUnparsedDepth = kPrCssValueMaxDepth / 2;

// css-typed-om-1/#reify-a-list-of-component-values, for tokens written as `text`: string segments and the var()
// references among them. Each fallback is its own unparsed value.
PrJsValue reifyTokens(PrJsRealm* realm, PrStringView text, uint32_t depth = 0) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsValue unparsed = newTyped(realm, &kUnparsedClass, typedFields(TypedKind_Unparsed));
    uint32_t count = depth < kUnparsedDepth ? prCssVariableReferences(text, nullptr, 0) : 0;
    RawArray<PrCssVariableReference> references;
    references.resize(count);
    prCssVariableReferences(text, references.data, count);
    uint32_t written = 0;   // byte at which the next string segment starts
    for (uint32_t i = 0; i < count; ++i) {
        const PrCssVariableReference& reference = references.data[i];
        if (reference.start > written)
            hold(realm, unparsed, prJsString(heap, {text.data + written, reference.start - written}));
        TypedObject fields = typedFields(TypedKind_VariableReference);
        fields.text = prRawStringCopy(reference.name);
        PrJsValue variable = newTyped(realm, &kVariableClass, fields);
        if (reference.hasFallback) {
            PrStringView fallback =
                {text.data + reference.fallbackStart, reference.fallbackEnd - reference.fallbackStart};
            hold(realm, variable, reifyTokens(realm, fallback, depth + 1));
        }
        hold(realm, unparsed, variable);
        written = reference.end;
    }
    if (written < text.size)
        hold(realm, unparsed, prJsString(heap, {text.data + written, text.size - written}));
    references.reset();
    return unparsed;
}

// Returns a numeric value as a unit value, or undefined for one in a unit that the Typed OM does not have.
PrJsValue reifyNumber(PrJsRealm* realm, const PrCssValueFields& fields) {
    PrCssNumericType type;
    if (fields.number.unit == PrCssUnit_Unknown || !unitType(fields.number.unit, &type))
        return prJsUndefined();
    return newUnit(realm, fields.number.value, fields.number.unit);
}

bool isNumericKind(PrCssValueKind kind) {
    return kind == PrCssValueKind_Integer || kind == PrCssValueKind_Number || kind == PrCssValueKind_Percentage ||
        kind == PrCssValueKind_Dimension;
}

// Writes a node of a calculation tree (css-values-4/#calculation-tree) as a math value, or undefined.
bool reifyCalculation(PrJsRealm* realm, const PrCssValue* value, uint32_t node, PrJsValue* out) {
    *out = prJsUndefined();
    PrCssValueFields fields = prCssValueFields(value, node);
    if (isNumericKind(fields.kind)) {
        *out = reifyNumber(realm, fields);
        return true;
    }
    TypedKind kind;
    if (fields.kind == PrCssValueKind_Calc) {
        constexpr TypedKind kOperators[] = {TypedKind_Sum, TypedKind_Product, TypedKind_Negate, TypedKind_Invert};
        kind = kOperators[fields.calc];
    } else if (fields.kind == PrCssValueKind_Function && fields.keyword == PrCssKeyword_Min) {
        kind = TypedKind_Min;
    } else if (fields.kind == PrCssValueKind_Function && fields.keyword == PrCssKeyword_Max) {
        kind = TypedKind_Max;
    } else if (fields.kind == PrCssValueKind_Function && fields.keyword == PrCssKeyword_Clamp) {
        kind = TypedKind_Clamp;
    } else {
        return true;
    }
    RawArray<PrJsValue> operands;
    bool ok = true;
    for (uint32_t child = node + 1; ok && child < prCssValueNext(value, node); child = prCssValueNext(value, child)) {
        PrCssValueFields at = prCssValueFields(value, child);
        if (at.kind == PrCssValueKind_Literal && at.literal == ',')
            continue;
        PrJsValue operand = prJsUndefined();
        ok = reifyCalculation(realm, value, at.kind == PrCssValueKind_Math ? child + 1 : child, &operand);
        if (ok && prJsValueIsUndefined(operand)) {
            operands.reset();
            return true;
        }
        operands.push(operand);
    }
    ok = ok && newMath(realm, kind, operands.data, operands.count, out);
    operands.reset();
    return ok;
}

// css-typed-om-1/#reify-a-math-expression: a calculation of one value is a sum of that value.
bool reifyMath(PrJsRealm* realm, const PrCssValue* value, uint32_t node, PrJsValue* out) {
    uint32_t root = node + 1;
    if (!reifyCalculation(realm, value, root, out))
        return false;
    if (prJsValueIsUndefined(*out) || !isNumericKind(prCssValueFields(value, root).kind))
        return true;
    PrJsValue single = *out;
    return newMath(realm, TypedKind_Sum, &single, 1, out);
}

// Writes a numeric argument of a transform function, or undefined. A plain zero is `zero`, which is the unit of the
// argument's length or angle, or a number.
bool reifyArgument(PrJsRealm* realm, const PrCssValue* value, uint32_t node, PrCssUnit zero, PrJsValue* out) {
    *out = prJsUndefined();
    PrCssValueFields fields = prCssValueFields(value, node);
    if (fields.kind == PrCssValueKind_Math)
        return reifyMath(realm, value, node, out);
    if ((fields.kind == PrCssValueKind_Integer || fields.kind == PrCssValueKind_Number) && zero != PrCssUnit_Number) {
        if (fields.number.value == 0)
            *out = newUnit(realm, 0, zero);
        return true;
    }
    if (isNumericKind(fields.kind))
        *out = reifyNumber(realm, fields);
    return true;
}

// css-typed-om-1/#reify-a-transform-function: writes a component, or undefined for a function that no component that
// this binding has describes.
bool reifyComponent(PrCssJs* binding, const PrCssValue* value, uint32_t node, PrJsValue* out) {
    PrJsRealm* realm = binding->realm;
    *out = prJsUndefined();
    PrCssValueFields function = prCssValueFields(value, node);
    if (function.kind != PrCssValueKind_Function)
        return true;
    uint32_t args[16];
    uint32_t count = 0;
    for (uint32_t child = node + 1; child < prCssValueNext(value, node); child = prCssValueNext(value, child)) {
        PrCssValueFields at = prCssValueFields(value, child);
        if (at.kind == PrCssValueKind_Literal && at.literal == ',')
            continue;
        if (count == 16)
            return true;
        args[count++] = child;
    }
    PrJsValue made[4];
    uint32_t madeCount = 0;
    bool ok = true;
    bool missing = false;
    auto add = [&](uint32_t at, PrCssUnit zero) {
        PrJsValue argument = prJsUndefined();
        ok = ok && reifyArgument(realm, value, args[at], zero, &argument);
        missing = missing || (ok && prJsValueIsUndefined(argument));
        made[madeCount++] = argument;
    };
    auto unit = [&](double number, PrCssUnit in) { made[madeCount++] = newUnit(realm, number, in); };
    auto component = [&](TypedKind kind, bool is2D) {
        if (!ok || missing)
            return ok;
        return construct(realm, kKindClasses[kind], typedFields(kind, PrCssUnit_Number, 0, is2D), made, madeCount, out);
    };
    PrCssKeyword name = function.keyword;
    switch (name) {
        case PrCssKeyword_Matrix:
        case PrCssKeyword_Matrix3d: {
            double values[16];
            for (uint32_t i = 0; i < count; ++i) {
                PrCssValueFields at = prCssValueFields(value, args[i]);
                if (at.kind != PrCssValueKind_Integer && at.kind != PrCssValueKind_Number)
                    return true;
                values[i] = at.number.value;
            }
            PrDomMatrix matrix;
            if (prDomMatrixFromValues(values, count, &matrix) != PrStatus_Ok)
                return true;
            PrJsValue held = prJsObjectValue(prDomJsMatrix(binding->dom, matrix));
            TypedObject fields = typedFields(TypedKind_Matrix, PrCssUnit_Number, 0, name == PrCssKeyword_Matrix);
            return construct(realm, &kMatrixComponentClass, fields, &held, 1, out);
        }
        case PrCssKeyword_Translate:
        case PrCssKeyword_Translatex:
        case PrCssKeyword_Translatey:
        case PrCssKeyword_Translatez:
        case PrCssKeyword_Translate3d:
        case PrCssKeyword_Scale:
        case PrCssKeyword_Scalex:
        case PrCssKeyword_Scaley:
        case PrCssKeyword_Scalez:
        case PrCssKeyword_Scale3d: {
            // Which argument gives x, y and z, and the identity value for a component that no argument gives.
            bool translate = name == PrCssKeyword_Translate || name == PrCssKeyword_Translatex ||
                name == PrCssKeyword_Translatey || name == PrCssKeyword_Translatez || name == PrCssKeyword_Translate3d;
            bool x = name == PrCssKeyword_Translatex || name == PrCssKeyword_Scalex;
            bool y = name == PrCssKeyword_Translatey || name == PrCssKeyword_Scaley;
            bool z = name == PrCssKeyword_Translatez || name == PrCssKeyword_Scalez;
            bool full = name == PrCssKeyword_Translate3d || name == PrCssKeyword_Scale3d;
            bool both = name == PrCssKeyword_Translate || name == PrCssKeyword_Scale;
            uint32_t from[3] = {
                x || both || full ? 0u : UINT32_MAX,
                y ? 0u : full ? 1u : both ? (count > 1 ? 1u : translate ? UINT32_MAX : 0u) : UINT32_MAX,
                z ? 0u : full ? 2u : UINT32_MAX,
            };
            PrCssUnit in = translate ? PrCssUnit_Px : PrCssUnit_Number;
            double identity = translate ? 0 : 1;
            for (uint32_t i = 0; i < 3; ++i) {
                if (from[i] == UINT32_MAX)
                    unit(identity, in);
                else
                    add(from[i], in);
            }
            return component(translate ? TypedKind_Translate : TypedKind_Scale, !z && !full);
        }
        case PrCssKeyword_Rotate:
        case PrCssKeyword_Rotatex:
        case PrCssKeyword_Rotatey:
        case PrCssKeyword_Rotatez:
        case PrCssKeyword_Rotate3d:
            if (name == PrCssKeyword_Rotate3d) {
                for (uint32_t i = 0; i < 4; ++i)
                    add(i, i < 3 ? PrCssUnit_Number : PrCssUnit_Deg);
            } else {
                // rotate() and rotateZ() rotate about z, rotateX() about x and rotateY() about y.
                uint32_t about = name == PrCssKeyword_Rotatex ? 0 : name == PrCssKeyword_Rotatey ? 1 : 2;
                for (uint32_t i = 0; i < 3; ++i)
                    unit(i == about ? 1 : 0, PrCssUnit_Number);
                add(0, PrCssUnit_Deg);
            }
            return component(TypedKind_Rotate, name == PrCssKeyword_Rotate);
        case PrCssKeyword_Skew:
            add(0, PrCssUnit_Deg);
            if (count > 1)
                add(1, PrCssUnit_Deg);
            else
                unit(0, PrCssUnit_Deg);
            return component(TypedKind_Skew, true);
        case PrCssKeyword_Skewx:
        case PrCssKeyword_Skewy:
            add(0, PrCssUnit_Deg);
            return component(name == PrCssKeyword_Skewx ? TypedKind_SkewX : TypedKind_SkewY, true);
        case PrCssKeyword_Perspective: {
            PrCssValueFields at = prCssValueFields(value, args[0]);
            if (at.kind == PrCssValueKind_Keyword && at.keyword == PrCssKeyword_None)
                made[madeCount++] = newKeyword(realm, "none");
            else
                add(0, PrCssUnit_Px);
            return component(TypedKind_Perspective, false);
        }
        default:
            return true;
    }
}

// css-typed-om-1/#reify-a-transform-list, for the trees from `first` up to `end`: a transform value, or undefined if a
// function is one that no component describes.
bool reifyTransform(PrCssJs* binding, const PrCssValue* value, uint32_t first, uint32_t end, PrJsValue* out) {
    PrJsRealm* realm = binding->realm;
    *out = prJsUndefined();
    RawArray<PrJsValue> components;
    bool ok = true;
    for (uint32_t tree = first; ok && tree < end; tree = prCssValueNext(value, tree)) {
        PrJsValue component = prJsUndefined();
        ok = reifyComponent(binding, value, tree, &component);
        if (ok && prJsValueIsUndefined(component)) {
            components.reset();
            return true;
        }
        components.push(component);
    }
    ok = ok && construct(realm, &kTransformClass, typedFields(TypedKind_Transform), components.data, components.count, out);
    components.reset();
    return ok;
}

// css-typed-om-1/#reify-color: writes the Color at `node` as a color value, or undefined for one with a channel that
// the Typed OM has no value for.
bool reifyColor(PrJsRealm* realm, const PrCssValue* value, uint32_t node, PrJsValue* out) {
    *out = prJsUndefined();
    PrCssValueFields color = prCssValueFields(value, node);
    ColorFunction function = ColorFunction_Color;
    switch (color.color.space) {
        case PrColorSpace_Srgb:
            function = color.color.legacy ? ColorFunction_Rgb : ColorFunction_Color;
            break;
        case PrColorSpace_Hsl:
            function = ColorFunction_Hsl;
            break;
        case PrColorSpace_Hwb:
            function = ColorFunction_Hwb;
            break;
        case PrColorSpace_Lab:
            function = ColorFunction_Lab;
            break;
        case PrColorSpace_Lch:
            function = ColorFunction_Lch;
            break;
        case PrColorSpace_Oklab:
            function = ColorFunction_Oklab;
            break;
        case PrColorSpace_Oklch:
            function = ColorFunction_Oklch;
            break;
        default:
            break;
    }
    PrCssColorChannel channels[4];
    prCssValueColorChannels(value, node, channels);
    PrJsValue made[4];
    for (uint32_t i = 0; i < 4; ++i) {
        PrCssValueFields at = prCssValueFields(value, channels[i].node);
        made[i] = prJsUndefined();
        if (at.kind == PrCssValueKind_Keyword) {
            made[i] = newKeyword(realm, prCssKeywordName(at.keyword));
        } else if (at.kind == PrCssValueKind_Math) {
            if (!reifyMath(realm, value, channels[i].node, &made[i]))
                return false;
        } else if (isNumericKind(at.kind)) {
            // A channel in the form that its type holds: a number if the type takes one, a percentage if it takes one,
            // and degrees for a hue written as a number. Each conversion uses what the two forms mean in the space.
            bool number = at.kind == PrCssValueKind_Integer || at.kind == PrCssValueKind_Number;
            double v = at.number.value;
            PrCssUnit unit = at.number.unit;
            ChannelType type = channelType(function, i);
            if (type == ChannelType_Percent && number) {
                v = v * channels[i].number / channels[i].percent;
                unit = PrCssUnit_Percent;
            } else if (type == ChannelType_Number && at.kind == PrCssValueKind_Percentage) {
                v = v * channels[i].percent / channels[i].number;
                unit = PrCssUnit_Number;
            } else if (type == ChannelType_Angle && number) {
                unit = PrCssUnit_Deg;
            }
            made[i] = reifyNumber(realm, numericFields(v, unit));
        }
        if (prJsValueIsUndefined(made[i]))
            return true;
    }
    if (function != ColorFunction_Color) {
        TypedObject fields = typedFields(TypedKind_Color);
        fields.colorFunction = function;
        return construct(realm, kColorClasses[function], fields, made, 4, out);
    }
    PrJsValue space = newKeyword(realm, prColorSpaceName(color.color.space));
    return newColor(realm, space, made, 3, made[3], out);
}

// Returns a style value of `kind` for `property` that holds the trees of `value` from `first` up to `end`.
PrJsValue newStyle(PrJsRealm* realm, TypedKind kind, const PrCssValue* value, uint32_t first, uint32_t end,
        const PrCssDeclarationName* property) {
    TypedObject fields = typedFields(kind);
    fields.property = prCssDeclarationNameCopy(property);
    fields.value = prCssValueCreate();
    for (uint32_t tree = first; tree < end; tree = prCssValueNext(value, tree))
        prCssValueAddTree(fields.value, value, tree);
    return newTyped(realm, kKindClasses[kind], fields);
}

// Reifies a value of `property`, or an item of a list-valued property, which is the trees from `first` up to `end`. A
// shorthand's value that has one component, a keyword or a number, is reified as that component.
bool reifyItem(PrCssJs* binding, const PrCssValue* value, uint32_t first, uint32_t end,
        const PrCssDeclarationName* property, PrJsValue* out) {
    PrJsRealm* realm = binding->realm;
    bool shorthand = property->property != PrCssProperty_Count && prCssPropertyLonghands(property->property, nullptr, 0) != 0;
    uint32_t single = first;
    while (single + 1 < end && prCssValueNext(value, single) == end &&
            prCssValueFields(value, single).kind == PrCssValueKind_Longhand)
        ++single;
    *out = prJsUndefined();
    if (single < end && prCssValueNext(value, single) == end) {
        PrCssValueFields fields = prCssValueFields(value, single);
        PrColor8 color;
        switch (fields.kind) {
            case PrCssValueKind_Keyword:
                // A color is a CSSStyleValue, although css-typed-om-1/#reify-color makes it a CSSColorValue.
                if (shorthand || !prCssColorFromKeyword(fields.keyword, &color))
                    *out = newKeyword(realm, prCssKeywordName(fields.keyword));
                break;
            case PrCssValueKind_Ident: {
                PrRawString text = prCssValueSerialize(value, single, end);
                *out = newKeyword(realm, prRawStringView(&text));
                prRawStringReset(&text);
                break;
            }
            // A property name holds only characters that serialize as themselves.
            case PrCssValueKind_Property:
                *out = newKeyword(realm, fields.text);
                break;
            case PrCssValueKind_Url:
                if (!shorthand)
                    *out = newStyle(realm, TypedKind_Image, value, first, end, property);
                break;
            case PrCssValueKind_Math:
                if (!shorthand && !reifyMath(realm, value, single, out))
                    return false;
                break;
            default:
                if (isNumericKind(fields.kind))
                    *out = reifyNumber(realm, fields);
                break;
        }
        if (!prJsValueIsUndefined(*out))
            return true;
    }
    if (property->property == PrCssProperty_Transform) {
        if (!reifyTransform(binding, value, first, end, out))
            return false;
        if (!prJsValueIsUndefined(*out))
            return true;
    }
    *out = newStyle(realm, TypedKind_Style, value, first, end, property);
    return true;
}

// css-typed-om-1/#reify-property: passes to `each` the objects of `value`, a declared value of `property`, one per item
// for a list-valued property.
template <typename Each>
bool reifyValue(PrCssJs* binding, const PrCssValue* value, const PrCssDeclarationName* property, Each each) {
    PrJsRealm* realm = binding->realm;
    uint32_t size = prCssValueSize(value);
    if (size == 0)
        return true;
    bool custom = property->property == PrCssProperty_Count;
    if (custom || (prCssValueNext(value, 0) == size && prCssValueFields(value, 0).kind == PrCssValueKind_Tokens)) {
        PrCssValueFields tokens = prCssValueFields(value, 0);
        // css-variables-1/#serializing-custom-props: an empty custom property is a single space.
        PrStringView text = tokens.kind == PrCssValueKind_Tokens ? tokens.text : PrStringView{};
        each(reifyTokens(realm, custom && text.size == 0 ? " " : text));
        return true;
    }
    bool list = prCssPropertyListValued(property->property) && prCssPropertyLonghands(property->property, nullptr, 0) == 0;
    uint32_t start = 0;
    for (uint32_t tree = 0; tree <= size; tree = tree < size ? prCssValueNext(value, tree) : tree + 1) {
        if (tree < size) {
            PrCssValueFields fields = prCssValueFields(value, tree);
            if (!list || fields.kind != PrCssValueKind_Literal || fields.literal != ',')
                continue;
        }
        PrJsValue item = prJsUndefined();
        if (!reifyItem(binding, value, start, tree, property, &item))
            return false;
        each(item);
        start = tree < size ? prCssValueNext(value, tree) : tree;
    }
    return true;
}

// Writes the objects of `value` for `property`, as an array.
bool reifyArray(PrCssJs* binding, const PrCssValue* value, const PrCssDeclarationName* property, PrJsValue* out) {
    PrJsObject* array = prJsObjectCreateArray(binding->realm);
    *out = prJsObjectValue(array);
    return reifyValue(binding, value, property, [&](PrJsValue item) { prJsArrayPush(array, item); });
}

// Writes the first object of `value` for `property`, or undefined if there is none.
bool reifyFirst(PrCssJs* binding, const PrCssValue* value, const PrCssDeclarationName* property, PrJsValue* out) {
    *out = prJsUndefined();
    return reifyValue(binding, value, property, [&](PrJsValue item) {
        if (prJsValueIsUndefined(*out))
            *out = item;
    });
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSStyleValue (css-typed-om-1/#cssstylevalue)

template <const PrJsHostClass* Class>
bool styleValueToString(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (typedThis(call, Class) == nullptr || styleValueOf(realm, prJsCallThis(call)) == nullptr)
        return false;
    PrTextBuffer text = {};
    bool ok = serializeValue(bindingOf(context), prJsCallThis(call), &text);
    if (ok)
        prJsCallReturn(call, prJsString(prJsRealmHeap(realm), prTextBufferView(&text)));
    prTextBufferReset(&text);
    return ok;
}

// Reads a property argument, the name that script's string refers to in a block of properties: a property or a custom
// property, whose name the caller resets with prCssDeclarationNameReset. Throws a TypeError if it is neither.
bool propertyArgument(PrJsRealm* realm, PrJsValue input, PrCssDeclarationName* out) {
    *out = prCssDeclarationNameFromProperty(PrCssProperty_Count);
    PrStringView text = {};
    if (!usvText(realm, input, &text))
        return false;
    return prCssPropertyNameFromText(text, out) || typeError(realm, "Not a property");
}

// parse and parseAll, by `All`.
template <bool All>
bool styleValueParse(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    PrCssDeclarationName property = {};
    PrStringView text = {};
    if (!propertyArgument(realm, prJsCallArg(call, 0), &property) || !usvText(realm, prJsCallArg(call, 1), &text)) {
        prCssDeclarationNameReset(&property);
        return false;
    }
    PrCssValue* value = treeAcquire(binding);
    PrStatus status = prCssValueParse(&property, text, value);
    PrJsValue reified = prJsUndefined();
    bool ok = false;
    // css-typed-om-1/#parse-a-cssstylevalue: a name that is no property, and a value that its grammar does not match,
    // throw a TypeError.
    if (status == PrStatus_InvalidData)
        ok = typeError(realm, "Not a property");
    else if (status != PrStatus_Ok)
        ok = typeError(realm, "The value does not match the property's grammar");
    else if (All)
        ok = reifyArray(binding, value, &property, &reified);
    else
        ok = reifyFirst(binding, value, &property, &reified);
    treeRelease(binding, value);
    prCssDeclarationNameReset(&property);
    return ok && prJsCallReturn(call, reified);
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSKeywordValue, CSSUnparsedValue and CSSVariableReferenceValue

// css-typed-om-1/#dom-csskeywordvalue-csskeywordvalue and
// css-typed-om-1/#dom-cssvariablereferencevalue-cssvariablereferencevalue, by `Kind`. The fallback is an unparsed value
// or null.
template <TypedKind Kind>
bool textConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    PrStringView text = {};
    if (!usvText(realm, prJsCallArg(call, 0), &text))
        return false;
    TypedObject fields = typedFields(Kind);
    fields.text = prRawStringCopy(text);
    PrJsValue made = prJsUndefined();
    if (Kind == TypedKind_Keyword)
        return construct(realm, &kKeywordClass, fields, nullptr, 0, &made) && prJsCallReturn(call, made);
    PrJsValue fallback = prJsCallArg(call, 1);
    if (prJsValueIsUndefined(fallback))
        fallback = prJsNull();
    if (!prJsValueIsNull(fallback) && prJsValueHandle(fallback, &kUnparsedClass) == nullptr) {
        prRawStringReset(&fields.text);
        return typeError(realm, "Expected a CSSUnparsedValue");
    }
    return construct(realm, &kVariableClass, fields, &fallback, 1, &made) && prJsCallReturn(call, made);
}

// A keyword's value, or a variable reference's name: a member of `Class`, whose objects alone it takes as `this`.
template <const PrJsHostClass* Class>
bool textGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, Class);
    return object != nullptr &&
        prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), prRawStringView(&object->text)));
}

template <const PrJsHostClass* Class>
bool textSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    TypedObject* object = typedThis(call, Class);
    PrStringView text = {};
    if (object == nullptr || !usvText(realm, prJsCallArg(call, 0), &text))
        return false;
    PrRawString previous = object->text;
    object->text = prRawStringCopy(text);
    if (!valid(realm, object)) {
        prRawStringReset(&object->text);
        object->text = previous;
        return false;
    }
    prRawStringReset(&previous);
    return true;
}

// The values of a sequence argument, each converted by `item`.
template <typename Item>
bool sequence(PrJsRealm* realm, PrJsValue value, RawArray<PrJsValue>* out, Item item) {
    struct Context {
        PrJsRealm* realm;
        RawArray<PrJsValue>* out;
        Item* item;
    } context = {realm, out, &item};
    auto each = [](void* PR_NULLABLE data, PrJsValue element) {
        Context* at = static_cast<Context*>(data);
        PrJsValue made = prJsUndefined();
        if (!(*at->item)(element, &made))
            return false;
        at->out->push(made);
        return true;
    };
    return prJsValueSequence(realm, value, each, &context);
}

// An unparsed value's segment: a variable reference, or anything else as a string.
bool segmentOf(PrJsRealm* realm, PrJsValue value, PrJsValue* out) {
    if (prJsValueHandle(value, &kVariableClass) != nullptr) {
        *out = value;
        return true;
    }
    PrStringView text = {};
    if (!prJsValueToString(realm, value, &text))
        return false;
    *out = prJsString(prJsRealmHeap(realm), text);
    return true;
}

// The indexed setter of an unparsed value's segments (css-typed-om-1/#cssunparsedvalue) and of a transform value's
// components (css-typed-om-1/#csstransformvalue): sets the item at `index`, or appends one at the index after the last.
// A segment can make a value contain itself, which only flattening detects, as a value that is too deep.
bool heldSetIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue value) {
    TypedObject* object = typedOfHandle(handle);
    // The value converts before the steps check the index, which the conversion may change the list under.
    PrJsValue item = value;
    if (object->kind == TypedKind_Unparsed && !segmentOf(realm, value, &item))
        return false;
    if (object->kind == TypedKind_Transform && prJsValueHandle(value, &kComponentClass) == nullptr)
        return typeError(realm, "Expected a CSSTransformComponent");
    if (index > object->held.count)
        return rangeError(realm, "Index out of range");
    if (index == object->held.count)
        object->held.push({});
    setHeld(realm, object, index, item);
    return true;
}

bool unparsedConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    RawArray<PrJsValue> segments;
    PrJsValue made = prJsUndefined();
    bool ok = sequence(realm, prJsCallArg(call, 0), &segments,
        [&](PrJsValue value, PrJsValue* out) { return segmentOf(realm, value, out); });
    ok = ok && construct(realm, &kUnparsedClass, typedFields(TypedKind_Unparsed), segments.data, segments.count, &made);
    segments.reset();
    return ok && prJsCallReturn(call, made);
}

// ---------------------------------------------------------------------------------------------------------------------
// Held objects

// The object that the receiver, an object of `Class`, holds at `Index`, or null if it holds none there.
template <const PrJsHostClass* Class, uint32_t Index>
bool heldGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, Class);
    if (object == nullptr)
        return false;
    PrJsValue held = heldAt(object, Index);
    return prJsCallReturn(call, prJsValueIsUndefined(held) ? prJsNull() : held);
}

// Replaces the object that the receiver, an object of `Class`, holds at `Index`, rectified as `Rectifies` says. Keeps
// the replacement if the receiver is then allowed by its setters, and throws a TypeError if not.
template <const PrJsHostClass* Class, uint32_t Index, Rectify Rectifies>
bool heldSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    TypedObject* object = typedThis(call, Class);
    PrJsValue value = prJsUndefined();
    if (object == nullptr || !rectified(realm, prJsCallArg(call, 0), Rectifies, &value))
        return false;
    PrJsValue previous = heldAt(object, Index);
    setHeld(realm, object, Index, value);
    if (valid(realm, object))
        return true;
    setHeld(realm, object, Index, previous);
    return false;
}

// The number of objects that the receiver, an object of `Class`, holds.
template <const PrJsHostClass* Class>
bool heldLength(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, Class);
    return object != nullptr && prJsCallReturn(call, prJsNumber(object->held.count));
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSNumericValue (css-typed-om-1/#numeric-value)

// The arithmetic operations of CSSNumericValue.
enum {
    Operation_Add,
    Operation_Sub,
    Operation_Mul,
    Operation_Div,
    Operation_Min,
    Operation_Max,
};
typedef uint8_t Operation;

// css-typed-om-1/#cssmath-negate-a-cssnumericvalue, or #cssnumericvalue-invert, of `value`. Throws a RangeError for the
// inverse of zero.
bool opposite(PrJsRealm* realm, PrJsValue value, bool invert, PrJsValue* out) {
    const TypedObject* object = typedOf(value);
    TypedKind wrapper = invert ? TypedKind_Invert : TypedKind_Negate;
    if (object->kind == wrapper) {
        *out = heldAt(object, 0);
        return true;
    }
    if (object->kind == TypedKind_Unit && (!invert || object->unit == PrCssUnit_Number)) {
        if (invert && object->number == 0)
            return rangeError(realm, "The result is out of range");
        *out = newUnit(realm, invert ? 1 / object->number : -object->number, object->unit);
        return true;
    }
    return newMath(realm, wrapper, &value, 1, out);
}

// Gathers the operands of the receiver combined with the arguments by `operation`. The receiver is flattened into its
// operands if a sum is added to or a product is multiplied. Each argument is rectified as a numeric value, negated if
// it is subtracted, and inverted if it divides.
bool gatherOperands(PrJsCall* call, const TypedObject* object, Operation operation, RawArray<PrJsValue>* out) {
    PrJsRealm* realm = prJsCallRealm(call);
    bool sum = operation == Operation_Add || operation == Operation_Sub;
    bool product = operation == Operation_Mul || operation == Operation_Div;
    if ((sum && object->kind == TypedKind_Sum) || (product && object->kind == TypedKind_Product)) {
        eachChild(object, [&](PrJsValue child) {
            out->push(child);
            return true;
        });
    } else {
        out->push(prJsCallThis(call));
    }
    for (uint32_t i = 0; i < prJsCallArgCount(call); ++i) {
        PrJsValue operand = prJsUndefined();
        if (!rectified(realm, prJsCallArg(call, i), Rectify_Numberish, &operand))
            return false;
        if (!isNumeric(typedOf(operand)->kind))
            return typeError(realm, "Expected a CSSNumericValue");
        if ((operation == Operation_Sub || operation == Operation_Div) &&
                !opposite(realm, operand, operation == Operation_Div, &operand))
            return false;
        out->push(operand);
    }
    return true;
}

// add, sub, mul, div, min and max, by `Op` (css-typed-om-1/#dom-cssnumericvalue-add and the methods after it).
template <Operation Op>
bool numericCombine(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    const TypedObject* receiver = typedThis(call, &kNumericClass);
    if (receiver == nullptr)
        return false;
    RawArray<PrJsValue> operands;
    if (!gatherOperands(call, receiver, Op, &operands)) {
        operands.reset();
        return false;
    }
    uint32_t count = operands.count;
    const TypedObject* first = typedOf(operands.data[0]);
    bool multiply = Op == Operation_Mul || Op == Operation_Div;

    // Unit values of the same unit combine into one unit value. So do products of unit values in which all but one are
    // numbers.
    bool units = true;
    PrCssUnit unit = multiply ? PrCssUnit(PrCssUnit_Number) : first->unit;
    double number = first->number;
    if (multiply)
        number = 1;
    else if (Op == Operation_Add || Op == Operation_Sub)
        number = 0;
    for (uint32_t i = 0; units && i < count; ++i) {
        const TypedObject* operand = typedOf(operands.data[i]);
        if (multiply) {
            units = operand->kind == TypedKind_Unit && (operand->unit == PrCssUnit_Number || unit == PrCssUnit_Number);
            if (units && operand->unit != PrCssUnit_Number)
                unit = operand->unit;
            number *= operand->number;
        } else {
            units = operand->kind == TypedKind_Unit && operand->unit == unit;
            double x = operand->number;
            if (Op == Operation_Min)
                number = x < number ? x : number;
            else if (Op == Operation_Max)
                number = x > number ? x : number;
            else
                number += x;
        }
    }
    if (units) {
        operands.reset();
        return prJsCallReturn(call, newUnit(realm, number, unit));
    }
    TypedKind kind = TypedKind_Sum;
    if (multiply)
        kind = TypedKind_Product;
    else if (Op == Operation_Min)
        kind = TypedKind_Min;
    else if (Op == Operation_Max)
        kind = TypedKind_Max;
    PrJsValue math = prJsUndefined();
    bool made = newMath(realm, kind, operands.data, count, &math);
    operands.reset();
    if (!made) {
        prJsExceptionTake(prJsRealmHeap(realm));
        return typeError(realm, "The values do not combine");
    }
    return prJsCallReturn(call, math);
}

bool numericEqualsMethod(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    if (typedThis(call, &kNumericClass) == nullptr)
        return false;
    PrCssValue* tree = treeAcquire(binding);
    PrCssValue* against = treeAcquire(binding);
    bool ok = flattenNumeric(realm, prJsCallThis(call), tree);
    bool equal = true;
    for (uint32_t i = 0; ok && i < prJsCallArgCount(call); ++i) {
        PrJsValue other = prJsUndefined();
        ok = rectified(realm, prJsCallArg(call, i), Rectify_Numberish, &other);
        bool numeric = ok && isNumeric(typedOf(other)->kind);
        prCssValueClear(against);
        bool flattened = numeric && flattenNumeric(realm, other, against);
        ok = ok && (!numeric || flattened);
        equal = equal && flattened && prCssValueEquals(tree, 0, against, 0);
    }
    treeRelease(binding, against);
    treeRelease(binding, tree);
    return ok && prJsCallReturn(call, prJsBool(equal));
}

// Reads a unit's name. Throws a SyntaxError if it names no unit (css-typed-om-1/#cssnumericvalue-create-a-type).
bool unitArgument(PrJsRealm* realm, PrJsValue value, PrCssUnit* out) {
    PrStringView name = {};
    if (!usvText(realm, value, &name))
        return false;
    return prCssUnitFromName(name, out) || domException(realm, "SyntaxError");
}

bool numericTo(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    PrCssUnit unit;
    if (typedThis(call, &kNumericClass) == nullptr || !unitArgument(realm, prJsCallArg(call, 0), &unit))
        return false;
    PrCssValue* tree = treeAcquire(binding);
    bool ok = flattenNumeric(realm, prJsCallThis(call), tree);
    PrCssNumericType type;
    double number = 0;
    if (ok && (!unitType(unit, &type) || prCssValueTo(tree, 0, unit, &number) != PrStatus_Ok))
        ok = typeError(realm, "The value cannot be written in that unit");
    treeRelease(binding, tree);
    return ok && prJsCallReturn(call, newUnit(realm, number, unit));
}

bool numericToSum(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    if (typedThis(call, &kNumericClass) == nullptr)
        return false;
    RawArray<PrCssUnit> units;
    bool ok = true;
    for (uint32_t i = 0; ok && i < prJsCallArgCount(call); ++i) {
        PrCssUnit unit;
        PrCssNumericType type;
        ok = unitArgument(realm, prJsCallArg(call, i), &unit);
        if (ok && !unitType(unit, &type))
            ok = typeError(realm, "The value cannot be written in that unit");
        if (ok)
            units.push(unit);
    }
    PrCssValue* tree = treeAcquire(binding);
    PrCssValue* sum = treeAcquire(binding);
    ok = ok && flattenNumeric(realm, prJsCallThis(call), tree);
    if (ok && prCssValueToSum(tree, 0, units.data, units.count, sum) != PrStatus_Ok)
        ok = typeError(realm, "The value cannot be written in those units");
    PrJsValue reified = prJsUndefined();
    ok = ok && reifyMath(realm, sum, 0, &reified);
    if (ok && prJsValueIsUndefined(reified))
        ok = typeError(realm, "The value cannot be written in those units");
    treeRelease(binding, sum);
    treeRelease(binding, tree);
    units.reset();
    return ok && prJsCallReturn(call, reified);
}

// css-typed-om-1/#dom-cssnumericvalue-type, as a CSSNumericType dictionary: the type that the value has kept since it
// was created.
bool numericType(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    const TypedObject* object = typedThis(call, &kNumericClass);
    if (object == nullptr)
        return false;
    if (!object->hasType)
        return typeError(realm, "The value has no type");
    const PrCssNumericType& numeric = object->type;
    constexpr PrStringView kBaseTypes[] = {"length", "angle", "time", "frequency", "resolution", "flex", "percent"};
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* dictionary = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    for (uint32_t i = 0; i < PrCssNumericBaseType_Count; ++i) {
        if (numeric.exponents[i] != 0)
            prJsObjectDefine(heap, dictionary, kBaseTypes[i], prJsNumber(numeric.exponents[i]), PrJsAttribute_All);
    }
    if (numeric.hasPercentHint)
        prJsObjectDefine(heap, dictionary, "percentHint", prJsString(heap, kBaseTypes[numeric.percentHint]),
            PrJsAttribute_All);
    return prJsCallReturn(call, prJsObjectValue(dictionary));
}

// Writes the CSSNumericValue that `text` parses to, or undefined if it is not one. Returns false if an exception
// interrupted it.
bool parseNumeric(PrCssJs* binding, PrStringView text, PrJsValue* out) {
    PrCssValue* value = treeAcquire(binding);
    bool ok = true;
    *out = prJsUndefined();
    if (prCssValueParseNumeric(text, value) == PrStatus_Ok) {
        PrCssValueFields fields = prCssValueFields(value, 0);
        if (fields.kind == PrCssValueKind_Math)
            ok = reifyMath(binding->realm, value, 0, out);
        else
            *out = reifyNumber(binding->realm, fields);
    }
    treeRelease(binding, value);
    return ok;
}

bool numericParse(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    PrStringView text = {};
    if (!usvText(realm, prJsCallArg(call, 0), &text))
        return false;
    PrJsValue reified = prJsUndefined();
    bool ok = parseNumeric(binding, text, &reified);
    if (ok && prJsValueIsUndefined(reified))
        ok = domException(realm, "SyntaxError");
    return ok && prJsCallReturn(call, reified);
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSUnitValue and the math values

bool unitConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    double number = 0;
    PrStringView name = {};
    if (!prJsValueToNumber(realm, prJsCallArg(call, 0), &number) || !usvText(realm, prJsCallArg(call, 1), &name))
        return false;
    if (!prF64IsFinite(number))
        return typeError(realm, "The value is not finite");
    PrCssUnit unit;
    if (!prCssUnitFromName(name, &unit))
        return typeError(realm, "Not a unit");
    PrJsValue made = prJsUndefined();
    return construct(realm, &kUnitClass, typedFields(TypedKind_Unit, unit, number), nullptr, 0, &made) &&
        prJsCallReturn(call, made);
}

bool unitNumber(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, &kUnitClass);
    return object != nullptr && prJsCallReturn(call, prJsNumber(object->number));
}

bool unitSetNumber(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    TypedObject* object = typedThis(call, &kUnitClass);
    double number = 0;
    if (object == nullptr || !prJsValueToNumber(realm, prJsCallArg(call, 0), &number))
        return false;
    if (!prF64IsFinite(number))
        return typeError(realm, "The value is not finite");
    object->number = number;
    return true;
}

bool unitName(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, &kUnitClass);
    return object != nullptr &&
        prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), prCssUnitName(object->unit)));
}

// css-typed-om-1/#enumdef-cssmathoperator
bool mathOperator(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, &kMathClass);
    if (object == nullptr)
        return false;
    constexpr PrStringView kOperators[] = {"sum", "product", "negate", "invert", "min", "max", "clamp"};
    return prJsCallReturn(call,
        prJsString(prJsRealmHeap(prJsCallRealm(call)), kOperators[object->kind - TypedKind_Sum]));
}

// The constructor of a math value that takes a list, of `Kind`. It holds its operands in a CSSNumericArray.
template <TypedKind Kind>
bool listConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    uint32_t count = prJsCallArgCount(call);
    if (count == 0)
        return domException(realm, "SyntaxError");
    RawArray<PrJsValue> operands;
    bool ok = true;
    for (uint32_t i = 0; ok && i < count; ++i) {
        PrJsValue operand = prJsUndefined();
        ok = rectified(realm, prJsCallArg(call, i), Rectify_Numberish, &operand);
        operands.push(operand);
    }
    PrJsValue made = prJsUndefined();
    ok = ok && newMath(realm, Kind, operands.data, count, &made);
    operands.reset();
    return ok && prJsCallReturn(call, made);
}

// Writes a new object of `kind` that holds `count` of `args`, each rectified as `rectify` says.
bool argumentsConstruct(PrJsRealm* realm, const PrJsValue* args, uint32_t count, TypedKind kind, const Rectify* rectify,
        bool is2D, PrJsValue* out) {
    PrJsValue children[4];
    for (uint32_t i = 0; i < count; ++i) {
        if (!rectified(realm, args[i], rectify[i], &children[i]))
            return false;
    }
    return construct(realm, kKindClasses[kind], typedFields(kind, PrCssUnit_Number, 0, is2D), children, count, out);
}

constexpr Rectify kNumberishArguments[] = {Rectify_Numberish, Rectify_Numberish, Rectify_Numberish, Rectify_Numberish};
constexpr Rectify kNumericArguments[] = {Rectify_None, Rectify_None, Rectify_None, Rectify_None};
constexpr Rectify kKeywordishArguments[] = {Rectify_Keywordish};

// The arguments of a call, at least `count` of them, or a TypeError.
bool arguments(PrJsCall* call, uint32_t count, PrJsValue* out) {
    if (prJsCallArgCount(call) < count)
        return typeError(prJsCallRealm(call), "Not enough arguments");
    for (uint32_t i = 0; i < count; ++i)
        out[i] = prJsCallArg(call, i);
    return true;
}

// The constructor of an object of `Kind` that holds its first `Count` arguments, each rectified as `Rectifies` says.
template <TypedKind Kind, uint32_t Count, const Rectify* PR_NONNULL Rectifies, bool Is2D = true>
bool fixedConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    PrJsValue args[4];
    PrJsValue made = prJsUndefined();
    return arguments(call, Count, args) && argumentsConstruct(realm, args, Count, Kind, Rectifies, Is2D, &made) &&
        prJsCallReturn(call, made);
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSTransformValue and the components (css-typed-om-1/#transformvalue-objects)

bool transformConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    RawArray<PrJsValue> components;
    auto component = [&](PrJsValue value, PrJsValue* out) {
        if (prJsValueHandle(value, &kComponentClass) == nullptr)
            return typeError(realm, "Expected a CSSTransformComponent");
        *out = value;
        return true;
    };
    bool ok = sequence(realm, prJsCallArg(call, 0), &components, component);
    if (ok && components.count == 0)
        ok = typeError(realm, "A transform has a component");
    PrJsValue made = prJsUndefined();
    ok = ok && construct(realm, &kTransformClass, typedFields(TypedKind_Transform), components.data, components.count, &made);
    components.reset();
    return ok && prJsCallReturn(call, made);
}

// Returns true if each component of a transform value is 2D.
bool transformIs2D(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, &kTransformClass);
    if (object == nullptr)
        return false;
    bool flat = true;
    for (uint32_t i = 0; flat && i < object->held.count; ++i) {
        const TypedObject* held = typedOf(object->held.data[i].value);
        flat = held != nullptr && held->is2D;
    }
    return prJsCallReturn(call, prJsBool(flat));
}

bool componentIs2D(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, &kComponentClass);
    return object != nullptr && prJsCallReturn(call, prJsBool(object->is2D));
}

// Setting is2D on a skew or a perspective does nothing. A skew is always 2D, and a perspective never is
// (css-typed-om-1/#dom-cssskew-is2d, css-typed-om-1/#dom-cssperspective-is2d).
bool componentSetIs2D(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, &kComponentClass);
    if (object == nullptr)
        return false;
    bool fixed = object->kind == TypedKind_Skew || object->kind == TypedKind_SkewX || object->kind == TypedKind_SkewY ||
        object->kind == TypedKind_Perspective;
    if (!fixed)
        object->is2D = prJsValueToBoolean(prJsCallArg(call, 0));
    return true;
}

// css-typed-om-1/#dom-csstranslate-csstranslate. An omitted z is 0px and makes the translation 2D.
bool translateConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    PrJsValue args[3];
    PrJsValue made = prJsUndefined();
    bool full = !prJsValueIsUndefined(prJsCallArg(call, 2));
    if (!arguments(call, full ? 3 : 2, args))
        return false;
    if (!full)
        args[2] = newUnit(realm, 0, PrCssUnit_Px);
    return argumentsConstruct(realm, args, 3, TypedKind_Translate, kNumericArguments, !full, &made) &&
        prJsCallReturn(call, made);
}

// css-typed-om-1/#dom-cssrotate-cssrotate. An angle alone rotates about z, in 2D.
bool rotateConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    constexpr Rectify kRotate[] = {Rectify_Numberish, Rectify_Numberish, Rectify_Numberish, Rectify_None};
    PrJsValue args[4];
    PrJsValue made = prJsUndefined();
    uint32_t count = prJsCallArgCount(call);
    if (count >= 4) {
        return arguments(call, 4, args) && argumentsConstruct(realm, args, 4, TypedKind_Rotate, kRotate, false, &made) &&
            prJsCallReturn(call, made);
    }
    if (count != 1)
        return typeError(realm, "CSSRotate takes an angle, or x, y, z and an angle");
    PrJsValue about[4] = {prJsNumber(0), prJsNumber(0), prJsNumber(1), prJsCallArg(call, 0)};
    return argumentsConstruct(realm, about, 4, TypedKind_Rotate, kRotate, true, &made) && prJsCallReturn(call, made);
}

// css-typed-om-1/#dom-cssscale-cssscale. An omitted z is 1 and makes the scale 2D.
bool scaleConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    PrJsValue args[3];
    PrJsValue made = prJsUndefined();
    bool full = !prJsValueIsUndefined(prJsCallArg(call, 2));
    if (!arguments(call, full ? 3 : 2, args))
        return false;
    if (!full)
        args[2] = prJsNumber(1);
    return argumentsConstruct(realm, args, 3, TypedKind_Scale, kNumberishArguments, !full, &made) &&
        prJsCallReturn(call, made);
}

// css-typed-om-1/#dom-cssmatrixcomponent-cssmatrixcomponent. The component holds a copy of a read-only matrix as a
// DOMMatrix, and a DOMMatrix itself. It is 2D as its options say, or otherwise if the matrix is 2D.
bool matrixConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    PrJsValue given = prJsCallArg(call, 0);
    PrDomMatrix* matrix = prDomJsMatrixFromValue(given, false);
    if (matrix == nullptr)
        return typeError(realm, "Expected a DOMMatrixReadOnly");
    bool is2D = matrix->is2D;
    PrJsValue options = prJsCallArg(call, 1);
    if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options)) {
        if (prJsValueObject(options) == nullptr)
            return typeError(realm, "The options are not an object");
        PrJsValue member = prJsUndefined();
        if (!prJsValueProperty(realm, options, "is2D", &member))
            return false;
        if (!prJsValueIsUndefined(member))
            is2D = prJsValueToBoolean(member);
    }
    PrJsValue held = given;
    if (prDomJsMatrixFromValue(given, true) == nullptr)
        held = prJsObjectValue(prDomJsMatrix(binding->dom, *matrix));
    PrJsValue made = prJsUndefined();
    TypedObject fields = typedFields(TypedKind_Matrix, PrCssUnit_Number, 0, is2D);
    return construct(realm, &kMatrixComponentClass, fields, &held, 1, &made) && prJsCallReturn(call, made);
}

bool matrixComponentGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    TypedObject* object = typedThis(call, &kMatrixComponentClass);
    return object != nullptr && prJsCallReturn(call, heldAt(object, 0));
}

bool matrixComponentSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    TypedObject* object = typedThis(call, &kMatrixComponentClass);
    if (object == nullptr)
        return false;
    if (prDomJsMatrixFromValue(prJsCallArg(call, 0), true) == nullptr)
        return typeError(realm, "Expected a DOMMatrix");
    setHeld(realm, object, 0, prJsCallArg(call, 0));
    return true;
}

// Writes the matrix of a transform component (css-typed-om-1/#dom-csstransformcomponent-tomatrix). Throws a TypeError
// for a component that holds a length that is no fixed number of pixels.
bool componentMatrix(PrCssJs* binding, PrJsValue component, PrDomMatrix* out) {
    PrJsRealm* realm = binding->realm;
    PrCssValue* tree = treeAcquire(binding);
    bool ok = flattenComponent(realm, component, tree);
    if (ok && prCssValueTransformMatrix(tree, 0, out) != PrStatus_Ok)
        ok = typeError(realm, "The transform has a length that no number of pixels gives");
    treeRelease(binding, tree);
    return ok;
}

// css-typed-om-1/#dom-csstransformvalue-tomatrix, and a component's toMatrix.
bool toMatrix(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    const TypedObject* object = typedThis(call, &kTypedClass);
    if (object == nullptr)
        return false;
    if (object->kind != TypedKind_Transform && !isComponent(object->kind))
        return typeError(binding->realm, "Illegal invocation");
    PrDomMatrix matrix = prDomMatrixIdentity();
    bool ok = true;
    if (object->kind != TypedKind_Transform) {
        ok = componentMatrix(binding, prJsCallThis(call), &matrix);
    } else {
        ok = eachChild(object, [&](PrJsValue component) {
            PrDomMatrix next;
            if (!componentMatrix(binding, component, &next))
                return false;
            prDomMatrixMultiply(&matrix, &next);
            return true;
        });
    }
    return ok && prJsCallReturn(call, prJsObjectValue(prDomJsMatrix(binding->dom, matrix)));
}

// ---------------------------------------------------------------------------------------------------------------------
// CSSColorValue and its subclasses (css-typed-om-1/#colorvalue-objects)

// The constructors of the color values other than CSSColor, which take three channels and an alpha, which is 1 if it is
// not given. Each argument converts, and then each is rectified.
template <ColorFunction Function>
bool colorConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    PrJsValue children[4];
    for (uint32_t i = 0; i < 4; ++i) {
        PrJsValue given = prJsCallArg(call, i);
        if (i == 3 && prJsValueIsUndefined(given))
            given = prJsNumber(1);
        if (!colorConvert(realm, given, channelType(Function, i), colorIdl(Function, i, i == 3), &children[i]))
            return false;
    }
    for (uint32_t i = 0; i < 4; ++i) {
        if (!colorRectify(realm, children[i], channelType(Function, i)))
            return false;
    }
    TypedObject fields = typedFields(TypedKind_Color);
    fields.colorFunction = Function;
    PrJsValue made = prJsUndefined();
    return construct(realm, kColorClasses[Function], fields, children, 4, &made) && prJsCallReturn(call, made);
}

// css-typed-om-1/#dom-csscolor-csscolor, which takes a color space, a sequence of channels, and an alpha, which is 1 if
// it is not given.
bool colorFunctionConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "a constructor must be called with new");
    PrJsValue space = prJsUndefined();
    if (!rectified(realm, prJsCallArg(call, 0), Rectify_Keywordish, &space))
        return false;
    RawArray<PrJsValue> channels{};
    bool ok = sequence(realm, prJsCallArg(call, 1), &channels, [&](PrJsValue value, PrJsValue* out) {
        return colorChannel(realm, value, ChannelType_Percent, ColorIdl_Channel, out);
    });
    PrJsValue alpha = prJsCallArg(call, 2);
    if (prJsValueIsUndefined(alpha))
        alpha = prJsNumber(1);
    PrJsValue made = prJsUndefined();
    ok = ok && colorChannel(realm, alpha, ChannelType_Percent, ColorIdl_Numberish, &alpha) &&
        newColor(realm, space, channels.data, channels.count, alpha, &made);
    channels.reset();
    return ok && prJsCallReturn(call, made);
}

// The setter of a color value's channel or alpha at `Index`. A CSSColor holds its color space, channels and alpha at 0,
// 1 and 2, and its channels' setter replaces the observable array's values.
template <const PrJsHostClass* Class, uint32_t Index>
bool colorSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    TypedObject* object = typedThis(call, Class);
    if (object == nullptr)
        return false;
    PrJsValue input = prJsCallArg(call, 0);
    PrJsValue value = prJsUndefined();
    ColorFunction function = object->colorFunction;
    bool ok = true;
    if (function != ColorFunction_Color) {
        ok = colorChannel(realm, input, channelType(function, Index), colorIdl(function, Index, Index == 3), &value);
    } else if (Index == 1) {
        return prJsObservableArraySet(realm, prJsValueObject(heldAt(object, 1)), input);
    } else if (Index == 0) {
        PrStringView text = {};
        if (prJsValueHandle(input, &kKeywordClass) != nullptr)
            value = input;
        else if ((ok = usvText(realm, input, &text)))
            value = newKeyword(realm, text);
    } else {
        ok = colorChannel(realm, input, ChannelType_Percent, ColorIdl_Numberish, &value);
    }
    if (!ok)
        return false;
    setHeld(realm, object, Index, value);
    return true;
}

// css-typed-om-1/#dom-csscolorvalue-parse, which returns a color value. A color keyword that names no channels becomes
// a keyword, and a color that is not absolute a CSSStyleValue.
bool colorParse(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    PrStringView text = {};
    if (!usvText(realm, prJsCallArg(call, 0), &text))
        return false;
    PrCssValue* tree = treeAcquire(binding);
    PrJsValue made = prJsUndefined();
    bool ok = prCssValueParseColor(text, tree) == PrStatus_Ok || domException(realm, "SyntaxError");
    PrCssValueFields fields = ok ? prCssValueFields(tree, 0) : PrCssValueFields{};
    if (ok && fields.kind == PrCssValueKind_Keyword)
        made = newKeyword(realm, prCssKeywordName(fields.keyword));
    else if (ok && fields.kind == PrCssValueKind_Color)
        ok = reifyColor(realm, tree, 0, &made);
    if (ok && prJsValueIsUndefined(made)) {
        PrCssDeclarationName none = prCssDeclarationNameFromProperty(PrCssProperty_Count);
        made = newStyle(realm, TypedKind_Style, tree, 0, prCssValueSize(tree), &none);
    }
    treeRelease(binding, tree);
    return ok && prJsCallReturn(call, made);
}

// ---------------------------------------------------------------------------------------------------------------------
// StylePropertyMapReadOnly and StylePropertyMap (css-typed-om-1/#the-stylepropertymap), which are views of a
// declaration block

// What a map's entries, keys and values give for each property.
enum {
    MapPart_Entries,
    MapPart_Keys,
    MapPart_Values,
};
typedef uint8_t MapPart;

PrCssStyleDeclaration* PR_NULLABLE mapThis(PrJsCall* call, const PrJsHostClass* hostClass) {
    void* handle = prJsCallThisHandle(call, hostClass);
    return handle != nullptr ? static_cast<PrCssStyleDeclaration*>(cssJsOwnedOf(handle)->object) : nullptr;
}

// get, getAll and has, by `Part`: 0 to 2.
template <uint32_t Part>
bool mapGet(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    PrCssStyleDeclaration* map = mapThis(call, &kMapReadOnlyClass);
    PrCssDeclarationName property = {};
    if (map == nullptr || !propertyArgument(realm, prJsCallArg(call, 0), &property)) {
        prCssDeclarationNameReset(&property);
        return false;
    }
    PrCssValue* value = treeAcquire(binding);
    PrJsValue answer = prJsUndefined();
    bool ok = true;
    if (prCssStyleDeclarationValue(map, &property, value) != PrStatus_Ok)
        ok = typeError(realm, "Not a property");
    else if (Part == 2)
        answer = prJsBool(prCssValueSize(value) != 0);
    else if (Part == 0)
        ok = reifyFirst(binding, value, &property, &answer);
    else
        ok = reifyArray(binding, value, &property, &answer);
    treeRelease(binding, value);
    prCssDeclarationNameReset(&property);
    return ok && prJsCallReturn(call, answer);
}

bool mapSize(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleDeclaration* map = mapThis(call, &kMapReadOnlyClass);
    return map != nullptr && prJsCallReturn(call, prJsNumber(prCssStyleDeclarationLength(map)));
}

// The map's entries, keys or values, by `Part`, as an array: [property, values] pairs, the properties, or the arrays of
// their values.
bool mapItems(PrCssJs* binding, PrCssStyleDeclaration* map, MapPart part, PrJsObject** out) {
    PrJsRealm* realm = binding->realm;
    PrJsHeap* heap = prJsRealmHeap(realm);
    *out = prJsObjectCreateArray(realm);
    PrCssValue* value = treeAcquire(binding);
    bool ok = true;
    for (uint32_t i = 0; ok && i < prCssStyleDeclarationLength(map); ++i) {
        PrCssDeclarationName name = {};
        prCssStyleDeclarationNameAt(map, i, &name);
        prCssValueClear(value);
        prCssStyleDeclarationValue(map, &name, value);
        PrJsValue items = prJsUndefined();
        ok = part == MapPart_Keys || reifyArray(binding, value, &name, &items);
        PrStringView key = prRawStringView(&name.author);
        if (name.property != PrCssProperty_Count)
            key = prCssPropertyName(name.property);
        PrJsValue keyValue = prJsString(heap, key);
        prCssDeclarationNameReset(&name);
        if (!ok)
            break;
        if (part == MapPart_Entries) {
            PrJsObject* pair = prJsObjectCreateArray(realm);
            prJsArrayPush(pair, keyValue);
            prJsArrayPush(pair, items);
            prJsArrayPush(*out, prJsObjectValue(pair));
        } else {
            prJsArrayPush(*out, part == MapPart_Keys ? keyValue : items);
        }
    }
    treeRelease(binding, value);
    return ok;
}

// entries, keys and values, by `Part`: an iterator of the items, which are read when the method is called.
template <MapPart Part>
bool mapIterate(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssStyleDeclaration* map = mapThis(call, &kMapReadOnlyClass);
    PrJsObject* items = nullptr;
    if (map == nullptr || !mapItems(bindingOf(context), map, Part, &items))
        return false;
    return prJsCallReturn(call, prJsObjectValue(prJsObjectCreateArrayIterator(realm, items)));
}

bool mapForEach(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssStyleDeclaration* map = mapThis(call, &kMapReadOnlyClass);
    PrJsObject* entries = nullptr;
    if (map == nullptr || !mapItems(bindingOf(context), map, MapPart_Entries, &entries))
        return false;
    PrJsValue callback = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(callback))
        return typeError(realm, "The callback is not a function");
    PrJsValue length = prJsUndefined();
    if (!prJsValueProperty(realm, prJsObjectValue(entries), "length", &length))
        return false;
    for (uint32_t i = 0; i < uint32_t(prJsValueNumber(length)); ++i) {
        PrJsValue pair = prJsUndefined();
        PrJsValue key = prJsUndefined();
        PrJsValue items = prJsUndefined();
        if (!prJsValueIndex(realm, prJsObjectValue(entries), i, &pair) || !prJsValueIndex(realm, pair, 0, &key) ||
                !prJsValueIndex(realm, pair, 1, &items))
            return false;
        PrJsValue args[3] = {items, key, prJsCallThis(call)};
        if (!prJsCall(realm, callback, prJsCallArg(call, 1), args, 3, nullptr))
            return false;
    }
    return true;
}

// Returns true if two declaration names name the same property.
bool propertyEquals(const PrCssDeclarationName& a, const PrCssDeclarationName& b) {
    if (a.property != b.property)
        return false;
    if (a.property != PrCssProperty_Count)
        return true;
    return prRawStringView(&a.author) == prRawStringView(&b.author);
}

// Returns true if a value holds tokens, which append() does not accept (css-typed-om-1/#dom-stylepropertymap-append).
bool holdsTokens(const PrCssValue* value) {
    for (uint32_t node = 0; node < prCssValueSize(value); ++node) {
        if (prCssValueFields(value, node).kind == PrCssValueKind_Tokens)
            return true;
    }
    return false;
}

// set and append, by `Append`. Each value is a CSSStyleValue, or a string parsed for the property
// (css-typed-om-1/#dom-stylepropertymap-set, css-typed-om-1/#dom-stylepropertymap-append).
template <bool Append>
bool mapSet(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = binding->realm;
    PrCssStyleDeclaration* map = mapThis(call, &kMapClass);
    PrCssDeclarationName property = {};
    if (map == nullptr || !propertyArgument(realm, prJsCallArg(call, 0), &property)) {
        prCssDeclarationNameReset(&property);
        return false;
    }
    uint32_t argc = prJsCallArgCount(call);
    bool list = property.property != PrCssProperty_Count && prCssPropertyListValued(property.property);
    bool ok = !((Append && !list) || (!list && argc > 2)) || typeError(realm, "The property does not take the values");
    PrCssValue* values = treeAcquire(binding);
    PrCssValue* parsed = treeAcquire(binding);
    for (uint32_t i = 1; ok && i < argc; ++i) {
        ok = i == 1 || addNode(realm, values, literalFields(','));
        PrJsValue argument = prJsCallArg(call, i);
        const TypedObject* object = typedOf(argument);
        if (ok && object != nullptr) {
            bool styled = object->kind == TypedKind_Style || object->kind == TypedKind_Image;
            bool taken = !(styled && !propertyEquals(object->property, property)) &&
                !(Append && object->kind == TypedKind_Unparsed);
            ok = (taken || typeError(realm, "The property does not take the value")) && flattenStyle(binding, argument, values);
            continue;
        }
        PrStringView text = {};
        ok = ok && usvText(realm, argument, &text);
        prCssValueClear(parsed);
        if (ok && (prCssValueParse(&property, text, parsed) != PrStatus_Ok || (Append && holdsTokens(parsed))))
            ok = typeError(realm, "The property does not take the value");
        for (uint32_t tree = 0; ok && tree < prCssValueSize(parsed); tree = prCssValueNext(parsed, tree))
            ok = built(realm, prCssValueAddTree(values, parsed, tree));
    }
    if (ok) {
        PrStatus status = PrStatus_Ok;
        if (Append)
            status = prCssStyleDeclarationAppendValue(map, &property, values);
        else
            status = prCssStyleDeclarationSetValue(map, &property, values, false);
        ok = status == PrStatus_Ok || typeError(realm, "The property does not take the values");
    }
    treeRelease(binding, parsed);
    treeRelease(binding, values);
    prCssDeclarationNameReset(&property);
    return ok;
}

bool mapDelete(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleDeclaration* map = mapThis(call, &kMapClass);
    PrCssDeclarationName property = {};
    bool ok = map != nullptr && propertyArgument(prJsCallRealm(call), prJsCallArg(call, 0), &property);
    if (ok)
        prCssStyleDeclarationRemoveProperty(map, &property, nullptr);
    prCssDeclarationNameReset(&property);
    return ok;
}

bool mapClear(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssStyleDeclaration* map = mapThis(call, &kMapClass);
    if (map == nullptr)
        return false;
    prCssStyleDeclarationSetCssText(map, "");
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The CSS namespace's factories (css-typed-om-1/#numeric-factory), one per unit, each creating a CSSUnitValue in that
// unit, which its context points to.

struct Units {
    PrCssUnit units[PrCssUnit_Count];
};

constexpr Units kUnits = [] {
    Units table = {};
    for (uint32_t i = 0; i < PrCssUnit_Count; ++i)
        table.units[i] = PrCssUnit(i);
    return table;
}();

bool factory(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    double number = 0;
    if (prJsCallArgCount(call) < 1)
        return typeError(realm, "Not enough arguments");
    if (!prJsValueToNumber(realm, prJsCallArg(call, 0), &number))
        return false;
    if (!prF64IsFinite(number))
        return typeError(realm, "The value is not finite");
    return prJsCallReturn(call, newUnit(realm, number, *static_cast<const PrCssUnit*>(context)));
}

// A factory's name: the unit's name as the namespace spells it, which is lowercase except for three units.
PrStringView factoryName(PrCssUnit unit) {
    switch (unit) {
        case PrCssUnit_Q:
            return "Q";
        case PrCssUnit_Hz:
            return "Hz";
        case PrCssUnit_KHz:
            return "kHz";
        default:
            return prCssUnitName(unit);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

constexpr PrJsMember kStyleValueMembers[] = {
    jsStaticOperation("parse", 2, styleValueParse<false>),
    jsStaticOperation("parseAll", 2, styleValueParse<true>),
    jsOperation("toString", 0, styleValueToString<&kStyleValueClass>),
};
constexpr PrJsMember kKeywordMembers[] = {jsAttribute("value", textGet<&kKeywordClass>, textSet<&kKeywordClass>)};
constexpr PrJsMember kUnparsedMembers[] = {jsAttribute("length", heldLength<&kUnparsedClass>)};
constexpr PrJsMember kVariableMembers[] = {
    jsAttribute("variable", textGet<&kVariableClass>, textSet<&kVariableClass>),
    jsAttribute("fallback", heldGet<&kVariableClass, 0>),
};

constexpr PrJsMember kNumericMembers[] = {
    jsStaticOperation("parse", 1, numericParse),
    jsOperation("add", 0, numericCombine<Operation_Add>),
    jsOperation("sub", 0, numericCombine<Operation_Sub>),
    jsOperation("mul", 0, numericCombine<Operation_Mul>),
    jsOperation("div", 0, numericCombine<Operation_Div>),
    jsOperation("min", 0, numericCombine<Operation_Min>),
    jsOperation("max", 0, numericCombine<Operation_Max>),
    jsOperation("equals", 0, numericEqualsMethod),
    jsOperation("to", 1, numericTo),
    jsOperation("toSum", 0, numericToSum),
    jsOperation("type", 0, numericType),
};
constexpr PrJsMember kUnitMembers[] = {jsAttribute("value", unitNumber, unitSetNumber), jsAttribute("unit", unitName)};
constexpr PrJsMember kMathMembers[] = {jsAttribute("operator", mathOperator)};
template <const PrJsHostClass* Class>
constexpr PrJsMember kListMembers[] = {jsAttribute("values", heldGet<Class, 0>)};
template <const PrJsHostClass* Class>
constexpr PrJsMember kSingleMembers[] = {jsAttribute("value", heldGet<Class, 0>)};
constexpr PrJsMember kClampMembers[] = {
    jsAttribute("lower", heldGet<&kClampClass, 0>),
    jsAttribute("value", heldGet<&kClampClass, 1>),
    jsAttribute("upper", heldGet<&kClampClass, 2>),
};
constexpr PrJsMember kNumericArrayMembers[] = {jsAttribute("length", heldLength<&kNumericArrayClass>)};
constexpr PrJsMember kTransformMembers[] = {
    jsAttribute("length", heldLength<&kTransformClass>),
    jsAttribute("is2D", transformIs2D),
    jsOperation("toMatrix", 0, toMatrix),
};
constexpr PrJsMember kComponentMembers[] = {
    jsAttribute("is2D", componentIs2D, componentSetIs2D),
    jsOperation("toMatrix", 0, toMatrix),
    jsOperation("toString", 0, styleValueToString<&kComponentClass>),
};
constexpr PrJsMember kTranslateMembers[] = {
    jsAttribute("x", heldGet<&kTranslateClass, 0>, heldSet<&kTranslateClass, 0, Rectify_None>),
    jsAttribute("y", heldGet<&kTranslateClass, 1>, heldSet<&kTranslateClass, 1, Rectify_None>),
    jsAttribute("z", heldGet<&kTranslateClass, 2>, heldSet<&kTranslateClass, 2, Rectify_None>),
};
constexpr PrJsMember kRotateMembers[] = {
    jsAttribute("x", heldGet<&kRotateClass, 0>, heldSet<&kRotateClass, 0, Rectify_Numberish>),
    jsAttribute("y", heldGet<&kRotateClass, 1>, heldSet<&kRotateClass, 1, Rectify_Numberish>),
    jsAttribute("z", heldGet<&kRotateClass, 2>, heldSet<&kRotateClass, 2, Rectify_Numberish>),
    jsAttribute("angle", heldGet<&kRotateClass, 3>, heldSet<&kRotateClass, 3, Rectify_None>),
};
constexpr PrJsMember kScaleMembers[] = {
    jsAttribute("x", heldGet<&kScaleClass, 0>, heldSet<&kScaleClass, 0, Rectify_Numberish>),
    jsAttribute("y", heldGet<&kScaleClass, 1>, heldSet<&kScaleClass, 1, Rectify_Numberish>),
    jsAttribute("z", heldGet<&kScaleClass, 2>, heldSet<&kScaleClass, 2, Rectify_Numberish>),
};
constexpr PrJsMember kSkewMembers[] = {
    jsAttribute("ax", heldGet<&kSkewClass, 0>, heldSet<&kSkewClass, 0, Rectify_None>),
    jsAttribute("ay", heldGet<&kSkewClass, 1>, heldSet<&kSkewClass, 1, Rectify_None>),
};
constexpr PrJsMember kSkewXMembers[] =
    {jsAttribute("ax", heldGet<&kSkewXClass, 0>, heldSet<&kSkewXClass, 0, Rectify_None>)};
constexpr PrJsMember kSkewYMembers[] =
    {jsAttribute("ay", heldGet<&kSkewYClass, 0>, heldSet<&kSkewYClass, 0, Rectify_None>)};
constexpr PrJsMember kPerspectiveMembers[] =
    {jsAttribute("length", heldGet<&kPerspectiveClass, 0>, heldSet<&kPerspectiveClass, 0, Rectify_Keywordish>)};
constexpr PrJsMember kMatrixComponentMembers[] = {jsAttribute("matrix", matrixComponentGet, matrixComponentSet)};
constexpr PrJsMember kColorValueMembers[] = {jsStaticOperation("parse", 1, colorParse)};

// The channels of a color value, named `a`, `b` and `c`, and its alpha.
template <const PrJsHostClass* Class, JsName A, JsName B, JsName C>
constexpr PrJsMember kChannelMembers[] = {
    jsAttribute(A.view(), heldGet<Class, 0>, colorSet<Class, 0>),
    jsAttribute(B.view(), heldGet<Class, 1>, colorSet<Class, 1>),
    jsAttribute(C.view(), heldGet<Class, 2>, colorSet<Class, 2>),
    jsAttribute("alpha", heldGet<Class, 3>, colorSet<Class, 3>),
};

constexpr PrJsMember kColorMembers[] = {
    jsAttribute("colorSpace", heldGet<&kColorClass, 0>, colorSet<&kColorClass, 0>),
    jsAttribute("channels", heldGet<&kColorClass, 1>, colorSet<&kColorClass, 1>),
    jsAttribute("alpha", heldGet<&kColorClass, 2>, colorSet<&kColorClass, 2>),
};

constexpr PrJsMember kMapReadOnlyMembers[] = {
    jsOperation("get", 1, mapGet<0>),
    jsOperation("getAll", 1, mapGet<1>),
    jsOperation("has", 1, mapGet<2>),
    jsAttribute("size", mapSize),
    jsOperation("entries", 0, mapIterate<MapPart_Entries>),
    jsOperation("keys", 0, mapIterate<MapPart_Keys>),
    jsOperation("values", 0, mapIterate<MapPart_Values>),
    jsOperation("forEach", 1, mapForEach),
};
constexpr PrJsMember kMapMembers[] = {
    jsOperation("set", 1, mapSet<false>),
    jsOperation("append", 1, mapSet<true>),
    jsOperation("delete", 1, mapDelete),
    jsOperation("clear", 0, mapClear),
};

// A class's description: its interface, the interface that it extends, its constructor and the number of arguments that
// the constructor requires, and its members.
template <size_t Count>
constexpr PrJsClassDesc classDesc(const PrJsHostClass* hostClass, PrStringView parent,
        PrJsNativeFn PR_NULLABLE constructor, uint32_t length, const PrJsMember (&members)[Count], PrJsClassFlags flags = 0) {
    return {
        .name = hostClass->name,
        .parent = parent,
        .hostClass = hostClass,
        .constructor = constructor,
        .length = length,
        .members = members,
        .memberCount = uint32_t(Count),
        .flags = flags,
    };
}

constexpr PrJsClassDesc classDesc(const PrJsHostClass* hostClass, PrStringView parent) {
    return {.name = hostClass->name, .parent = parent, .hostClass = hostClass};
}

constexpr PrJsClassDesc kInterfaces[] = {
    classDesc(&kStyleValueClass, {}, nullptr, 0, kStyleValueMembers),
    classDesc(&kKeywordClass, "CSSStyleValue", textConstruct<TypedKind_Keyword>, 1, kKeywordMembers),
    classDesc(&kUnparsedClass, "CSSStyleValue", unparsedConstruct, 1, kUnparsedMembers, PrJsClassFlag_Iterable),
    classDesc(&kVariableClass, {}, textConstruct<TypedKind_VariableReference>, 1, kVariableMembers),
    classDesc(&kNumericClass, "CSSStyleValue", nullptr, 0, kNumericMembers),
    classDesc(&kUnitClass, "CSSNumericValue", unitConstruct, 2, kUnitMembers),
    classDesc(&kMathClass, "CSSNumericValue", nullptr, 0, kMathMembers),
    classDesc(&kSumClass, "CSSMathValue", listConstruct<TypedKind_Sum>, 0, kListMembers<&kSumClass>),
    classDesc(&kProductClass, "CSSMathValue", listConstruct<TypedKind_Product>, 0, kListMembers<&kProductClass>),
    classDesc(&kNegateClass, "CSSMathValue", fixedConstruct<TypedKind_Negate, 1, kNumberishArguments>, 1,
        kSingleMembers<&kNegateClass>),
    classDesc(&kInvertClass, "CSSMathValue", fixedConstruct<TypedKind_Invert, 1, kNumberishArguments>, 1,
        kSingleMembers<&kInvertClass>),
    classDesc(&kMinClass, "CSSMathValue", listConstruct<TypedKind_Min>, 0, kListMembers<&kMinClass>),
    classDesc(&kMaxClass, "CSSMathValue", listConstruct<TypedKind_Max>, 0, kListMembers<&kMaxClass>),
    classDesc(&kClampClass, "CSSMathValue", fixedConstruct<TypedKind_Clamp, 3, kNumberishArguments>, 3, kClampMembers),
    classDesc(&kNumericArrayClass, {}, nullptr, 0, kNumericArrayMembers, PrJsClassFlag_Iterable),
    classDesc(&kTransformClass, "CSSStyleValue", transformConstruct, 1, kTransformMembers, PrJsClassFlag_Iterable),
    classDesc(&kComponentClass, {}, nullptr, 0, kComponentMembers),
    classDesc(&kTranslateClass, "CSSTransformComponent", translateConstruct, 2, kTranslateMembers),
    classDesc(&kRotateClass, "CSSTransformComponent", rotateConstruct, 1, kRotateMembers),
    classDesc(&kScaleClass, "CSSTransformComponent", scaleConstruct, 2, kScaleMembers),
    classDesc(&kSkewClass, "CSSTransformComponent", fixedConstruct<TypedKind_Skew, 2, kNumericArguments>, 2,
        kSkewMembers),
    classDesc(&kSkewXClass, "CSSTransformComponent", fixedConstruct<TypedKind_SkewX, 1, kNumericArguments>, 1,
        kSkewXMembers),
    classDesc(&kSkewYClass, "CSSTransformComponent", fixedConstruct<TypedKind_SkewY, 1, kNumericArguments>, 1,
        kSkewYMembers),
    classDesc(&kPerspectiveClass, "CSSTransformComponent",
        fixedConstruct<TypedKind_Perspective, 1, kKeywordishArguments, false>, 1, kPerspectiveMembers),
    classDesc(&kMatrixComponentClass, "CSSTransformComponent", matrixConstruct, 1, kMatrixComponentMembers),
    classDesc(&kImageClass, "CSSStyleValue"),
    classDesc(&kColorValueClass, "CSSStyleValue", nullptr, 0, kColorValueMembers),
    classDesc(&kRgbClass, "CSSColorValue", colorConstruct<ColorFunction_Rgb>, 3, kChannelMembers<&kRgbClass, "r", "g", "b">),
    classDesc(&kHslClass, "CSSColorValue", colorConstruct<ColorFunction_Hsl>, 3, kChannelMembers<&kHslClass, "h", "s", "l">),
    classDesc(&kHwbClass, "CSSColorValue", colorConstruct<ColorFunction_Hwb>, 3, kChannelMembers<&kHwbClass, "h", "w", "b">),
    classDesc(&kLabClass, "CSSColorValue", colorConstruct<ColorFunction_Lab>, 3, kChannelMembers<&kLabClass, "l", "a", "b">),
    classDesc(&kLchClass, "CSSColorValue", colorConstruct<ColorFunction_Lch>, 3, kChannelMembers<&kLchClass, "l", "c", "h">),
    classDesc(&kOklabClass, "CSSColorValue", colorConstruct<ColorFunction_Oklab>, 3, kChannelMembers<&kOklabClass, "l",
        "a", "b">),
    classDesc(&kOklchClass, "CSSColorValue", colorConstruct<ColorFunction_Oklch>, 3, kChannelMembers<&kOklchClass, "l",
        "c", "h">),
    classDesc(&kColorClass, "CSSColorValue", colorFunctionConstruct, 2, kColorMembers),
    classDesc(&kMapReadOnlyClass, {}, nullptr, 0, kMapReadOnlyMembers),
    classDesc(&kMapClass, "StylePropertyMapReadOnly", nullptr, 0, kMapMembers),
};

} // namespace

const PrJsHostClass* cssJsStylePropertyMapClass() {
    return &kMapClass;
}

PrJsValue cssJsUnitValue(PrJsRealm* realm, double number, PrCssUnit unit) {
    return newUnit(realm, number, unit);
}

bool cssJsIsNumeric(PrJsValue value) {
    const TypedObject* object = typedOf(value);
    return object != nullptr && isNumeric(object->kind);
}

bool cssJsNumericTo(PrCssJs* binding, PrJsValue value, PrCssUnit unit, double* out) {
    if (!cssJsIsNumeric(value))
        return false;
    PrCssValue* tree = treeAcquire(binding);
    bool ok = flattenNumeric(binding->realm, value, tree) && prCssValueTo(tree, 0, unit, out) == PrStatus_Ok;
    treeRelease(binding, tree);
    return ok;
}

PrJsValue cssJsNumericParse(PrCssJs* binding, PrStringView text) {
    PrJsValue out = prJsUndefined();
    return parseNumeric(binding, text, &out) ? out : prJsUndefined();
}

void cssJsDefineTypedOm(PrCssJs* binding, PrJsObject* css) {
    PrJsRealm* realm = binding->realm;
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(realm, &interface, binding);
    // webidl/#define-the-iteration-methods: a pair iterable's @@iterator is its entries.
    PrJsObject* prototype = prJsRealmClassPrototype(realm, "StylePropertyMapReadOnly");
    PrJsValue entries = prJsUndefined();
    prJsValueProperty(realm, prJsObjectValue(prototype), "entries", &entries);
    prJsObjectDefineSymbol(binding->heap, prototype, PrJsWellKnownSymbol_Iterator, entries,
        PrJsAttribute_Writable | PrJsAttribute_Configurable);

    // A factory for each unit that a CSSUnitValue can have.
    for (uint32_t unit = 0; unit < PrCssUnit_Count; ++unit) {
        PrCssNumericType type;
        if (!unitType(PrCssUnit(unit), &type))
            continue;
        PrStringView name = factoryName(PrCssUnit(unit));
        void* context = const_cast<PrCssUnit*>(&kUnits.units[unit]);
        PrJsObject* function = prJsObjectCreateFunction(realm, name, 1, factory, context);
        prJsObjectDefine(binding->heap, css, name, prJsObjectValue(function),
            PrJsAttribute_Enumerable | PrJsAttribute_Writable | PrJsAttribute_Configurable);
    }
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
