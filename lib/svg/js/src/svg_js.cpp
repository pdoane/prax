// SVG in lib/js (pr/svg_js.h).
//
// The SVG DOM's objects are views of an element's typed attributes (pr/svg_dom.h). An animated member's object, such as
// an SVGAnimatedLength, is the same at each read: the element's wrapper keeps it, and it keeps its baseVal and animVal,
// so each lives by the element's tree, as the element's wrapper does. A value that is no element's lives by itself.

#include "pr/svg_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/css.h"
#include "pr/dom_js_binding.h"
#include "pr/dom_reflect_js.h"
#include "pr/float.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/svg.h"
#include "pr/svg_dom.h"
#include "pr/svg_element.h"
#include "pr/svg_types.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

PR_ASSUME_NONNULL_BEGIN

// The classes of the element interfaces: one of each PrSvgInterface, which is its index, and then the abstract ones.
enum {
    SvgClass_Graphics = PrSvgInterface_MPath + 1,
    SvgClass_Geometry,
    SvgClass_TextContent,
    SvgClass_TextPositioning,
    SvgClass_Gradient,
    SvgClass_TransferFunction,
    SvgClass_Animation,
    SvgClass_Count,
};
typedef uint32_t SvgClass;

struct PrSvgJs {
    PrDomJs* dom;
    PrCssJs* css;
    PrJsRealm* realm;
};

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of an SVG element's wrapper: an object of its animated members' objects by name, and relList.
// They follow CSSOM's and HTMLOrSVGElement's dataset (html/#htmlorsvgelement), which the elements of every namespace
// that includes it keep at kPrCssJsInternalCount.
constexpr uint32_t kInternalMembers = kPrCssJsInternalCount + 1;
constexpr uint32_t kInternalRelList = kPrCssJsInternalCount + 2;

// The internal values of an animated member's wrapper: its baseVal and its animVal.
constexpr uint32_t kInternalBaseVal = 0;
constexpr uint32_t kInternalAnimVal = 1;

// The members of the element interfaces that reflect an attribute as one of the SVG DOM's types: each member's name as
// the interface spells it, the attribute that it reflects, and which number of a pair it is (1 or 2, or 0 for the whole
// value).
#define PR_SVG_MEMBERS(M)                                                                                              \
    M(x, X, 0) M(y, Y, 0) M(width, Width, 0) M(height, Height, 0) M(rx, Rx, 0) M(ry, Ry, 0) M(cx, Cx, 0)             \
    M(cy, Cy, 0) M(r, R, 0) M(x1, X1, 0) M(y1, Y1, 0) M(x2, X2, 0) M(y2, Y2, 0) M(fx, Fx, 0) M(fy, Fy, 0)            \
    M(fr, Fr, 0) M(refX, RefX, 0) M(refY, RefY, 0) M(markerWidth, MarkerWidth, 0) M(markerHeight, MarkerHeight, 0)  \
    M(textLength, TextLength, 0) M(startOffset, StartOffset, 0) M(pathLength, PathLength, 0) M(offset, Offset, 0)   \
    M(slope, Slope, 0) M(intercept, Intercept, 0) M(amplitude, Amplitude, 0) M(exponent, Exponent, 0) M(k1, K1, 0)  \
    M(k2, K2, 0) M(k3, K3, 0) M(k4, K4, 0) M(divisor, Divisor, 0) M(bias, Bias, 0)                                  \
    M(kernelUnitLengthX, KernelUnitLength, 1) M(kernelUnitLengthY, KernelUnitLength, 2)                             \
    M(surfaceScale, SurfaceScale, 0) M(diffuseConstant, DiffuseConstant, 0)                                         \
    M(specularConstant, SpecularConstant, 0) M(specularExponent, SpecularExponent, 0) M(azimuth, Azimuth, 0)        \
    M(elevation, Elevation, 0) M(z, Z, 0) M(pointsAtX, PointsAtX, 0) M(pointsAtY, PointsAtY, 0)                     \
    M(pointsAtZ, PointsAtZ, 0) M(limitingConeAngle, LimitingConeAngle, 0) M(scale, Scale, 0) M(dx, Dx, 0)           \
    M(dy, Dy, 0) M(stdDeviationX, StdDeviation, 1) M(stdDeviationY, StdDeviation, 2) M(radiusX, Radius, 1)          \
    M(radiusY, Radius, 2) M(baseFrequencyX, BaseFrequency, 1) M(baseFrequencyY, BaseFrequency, 2) M(seed, Seed, 0)  \
    M(orderX, Order, 1) M(orderY, Order, 2) M(targetX, TargetX, 0) M(targetY, TargetY, 0)                           \
    M(numOctaves, NumOctaves, 0) M(preserveAlpha, PreserveAlpha, 0) M(lengthAdjust, LengthAdjust, 0)                \
    M(method, Method, 0) M(spacing, Spacing, 0) M(side, Side, 0) M(markerUnits, MarkerUnits, 0)                     \
    M(orientType, Orient, 0)                                                                                        \
    M(gradientUnits, GradientUnits, 0) M(spreadMethod, SpreadMethod, 0) M(patternUnits, PatternUnits, 0)            \
    M(patternContentUnits, PatternContentUnits, 0) M(filterUnits, FilterUnits, 0)                                   \
    M(primitiveUnits, PrimitiveUnits, 0) M(mode, Mode, 0) M(type, Type, 0) M(operator, Operator, 0)                 \
    M(edgeMode, EdgeMode, 0) M(xChannelSelector, XChannelSelector, 0) M(yChannelSelector, YChannelSelector, 0)      \
    M(stitchTiles, StitchTiles, 0) M(clipPathUnits, ClipPathUnits, 0) M(maskUnits, MaskUnits, 0)                    \
    M(maskContentUnits, MaskContentUnits, 0) M(orientAngle, Orient, 0) M(viewBox, ViewBox, 0)                       \
    M(preserveAspectRatio, PreserveAspectRatio, 0) M(transform, Transform, 0)                                       \
    M(gradientTransform, GradientTransform, 0) M(patternTransform, PatternTransform, 0) M(rotate, Rotate, 0)        \
    M(values, Values, 0) M(tableValues, TableValues, 0) M(kernelMatrix, KernelMatrix, 0) M(href, Href, 0)           \
    M(target, Target, 0) M(result, Result, 0) M(in1, In, 0) M(in2, In2, 0) M(crossOrigin, Crossorigin, 0)           \
    M(className, Class, 0) M(requiredExtensions, RequiredExtensions, 0) M(systemLanguage, SystemLanguage, 0)       \
    M(points, Points, 0) M(animatedPoints, Points, 0)

#define PR_SVG_MEMBER_ENUMERATOR(name, attribute, part) SvgMember_##name,
enum {
    PR_SVG_MEMBERS(PR_SVG_MEMBER_ENUMERATOR)
    SvgMember_Count,
};
#undef PR_SVG_MEMBER_ENUMERATOR

// What each member reflects.
struct Member {
    PrStringView name;
    PrSvgAttribute attribute;
    uint8_t part;
};

#define PR_SVG_MEMBER_ENTRY(name, attribute, part) {#name, PrSvgAttribute_##attribute, part},
constexpr Member kMembers[] = {PR_SVG_MEMBERS(PR_SVG_MEMBER_ENTRY)};
#undef PR_SVG_MEMBER_ENTRY
static_assert(countOf(kMembers) == SvgMember_Count);

// The types of member: an animated value's interface, or a list that is the element's member itself.
enum {
    AnimatedType_Boolean,
    AnimatedType_Enumeration,
    AnimatedType_Integer,
    AnimatedType_Number,
    AnimatedType_String,
    AnimatedType_Length,
    AnimatedType_Angle,
    AnimatedType_Rect,
    AnimatedType_PreserveAspectRatio,
    AnimatedType_NumberList,
    AnimatedType_LengthList,
    AnimatedType_TransformList,
    AnimatedType_Count,
    AnimatedType_StringList = AnimatedType_Count, // requiredExtensions and systemLanguage
    AnimatedType_PointList,                       // points and animatedPoints
                                                  // (SVG2/shapes.html#InterfaceSVGAnimatedPoints)
};
typedef uint8_t AnimatedType;

PrSvgJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrSvgJs*>(context);
}

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

bool domException(PrJsRealm* realm, PrStringView name) {
    return prWebIdlJsThrow(realm, name, "");
}

// Throws the exception of a failed status of pr/svg_dom.h.
bool throwStatus(PrJsRealm* realm, PrStatus status) {
    switch (status) {
        case PrStatus_ReadOnly: return domException(realm, "NoModificationAllowedError");
        case PrStatus_OutOfRange: return domException(realm, "IndexSizeError");
        case PrStatus_Syntax: return domException(realm, "SyntaxError");
        case PrStatus_InvalidData: return typeError(realm, "The value is not one of the enumeration's");
        default: return domException(realm, "NotSupportedError");
    }
}

// Sets the call's result to `value`, or throws for a failed status.
bool statusResult(PrJsCall* call, PrStatus status, PrJsValue value = prJsUndefined()) {
    return status == PrStatus_Ok ? prJsCallReturn(call, value) : throwStatus(prJsCallRealm(call), status);
}

// ---------------------------------------------------------------------------------------------------------------------
// Conversions

// A float (webidl/#js-float), which must be finite.
bool toFloat(PrJsRealm* realm, PrJsValue value, float* out) {
    double number = 0;
    if (!webIdlJsToDouble(realm, value, true, &number))
        return false;
    if (!prF32IsFinite(float(number)))
        return typeError(realm, "The value is not a finite float");
    *out = float(number);
    return true;
}

// An unrestricted float (webidl/#js-unrestricted-float).
bool toUnrestrictedFloat(PrJsRealm* realm, PrJsValue value, float* out) {
    double number = 0;
    if (!prJsValueToNumber(realm, value, &number))
        return false;
    *out = float(number);
    return true;
}

bool toUnsignedShort(PrJsRealm* realm, PrJsValue value, uint16_t* out) {
    double number = 0;
    if (!webIdlJsToInteger(realm, value, 16, false, &number))
        return false;
    *out = uint16_t(number);
    return true;
}

bool toUnsignedLong(PrJsRealm* realm, PrJsValue value, uint32_t* out) {
    double number = 0;
    if (!webIdlJsToInteger(realm, value, 32, false, &number))
        return false;
    *out = uint32_t(number);
    return true;
}

bool toLong(PrJsRealm* realm, PrJsValue value, int32_t* out) {
    double number = 0;
    if (!webIdlJsToInteger(realm, value, 32, true, &number))
        return false;
    *out = int32_t(number);
    return true;
}

bool argFloat(PrJsCall* call, uint32_t index, float* out) {
    return toFloat(prJsCallRealm(call), prJsCallArg(call, index), out);
}

bool argUnsignedLong(PrJsCall* call, uint32_t index, uint32_t* out) {
    return toUnsignedLong(prJsCallRealm(call), prJsCallArg(call, index), out);
}

// A dictionary argument: true in `present` if it is an object, false if it is undefined or null, and a TypeError for
// any other value.
bool dictionary(PrJsRealm* realm, PrJsValue value, bool* present) {
    *present = false;
    if (prJsValueIsUndefined(value) || prJsValueIsNull(value))
        return true;
    if (prJsValueObject(value) == nullptr)
        return typeError(realm, "The value is not a dictionary");
    *present = true;
    return true;
}

// A dictionary's boolean member, or `fallback` if it is undefined.
bool memberBool(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, bool fallback, bool* out) {
    PrJsValue member = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &member))
        return false;
    *out = prJsValueIsUndefined(member) ? fallback : prJsValueToBoolean(member);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// The objects of the SVG DOM

PrJsOpaqueRoot elementRoot(PrSvgElement* element) {
    return prDomJsNodeRoot(prSvgElementAsNode(element));
}

// An animated member's object: the element whose attribute it reflects, and which number of a pair it is.
struct Animated {
    PrSvgElement* element;              // holds a reference
    uint32_t references;
    PrSvgAttribute attribute;
    uint8_t part;
};

Animated* animatedOf(void* handle) {
    return static_cast<Animated*>(handle);
}

void animatedRelease(void* handle) {
    Animated* animated = animatedOf(handle);
    if (--animated->references != 0)
        return;
    prDomNodeRelease(prSvgElementAsNode(animated->element));
    prMemoryFree(animated);
}

constexpr PrJsHostClass animatedClass(PrStringView name) {
    return {
        .name = name,
        .retainFn = [](void* handle) { ++animatedOf(handle)->references; },
        .releaseFn = animatedRelease,
        .rootFn = [](void* handle) { return elementRoot(animatedOf(handle)->element); },
    };
}

// The classes of the animated values, by AnimatedType.
constexpr PrJsHostClass kAnimatedClasses[] = {
    animatedClass("SVGAnimatedBoolean"),
    animatedClass("SVGAnimatedEnumeration"),
    animatedClass("SVGAnimatedInteger"),
    animatedClass("SVGAnimatedNumber"),
    animatedClass("SVGAnimatedString"),
    animatedClass("SVGAnimatedLength"),
    animatedClass("SVGAnimatedAngle"),
    animatedClass("SVGAnimatedRect"),
    animatedClass("SVGAnimatedPreserveAspectRatio"),
    animatedClass("SVGAnimatedNumberList"),
    animatedClass("SVGAnimatedLengthList"),
    animatedClass("SVGAnimatedTransformList"),
};
static_assert(countOf(kAnimatedClasses) == AnimatedType_Count);

PrSvgDomValue* valueOf(void* handle) {
    return static_cast<PrSvgDomValue*>(handle);
}

// A value lives by its element's tree, and a detached value by itself.
PrJsOpaqueRoot valueRoot(void* handle) {
    PrSvgElement* element = prSvgDomValueElement(valueOf(handle));
    return element != nullptr ? elementRoot(element) : PrJsOpaqueRoot{.identity = handle, .kind = nullptr};
}

constexpr PrJsHostClass valueClass(PrStringView name) {
    return {
        .name = name,
        .retainFn = [](void* handle) { prSvgDomValueRetain(valueOf(handle)); },
        .releaseFn = [](void* handle) { prSvgDomValueRelease(valueOf(handle)); },
        .rootFn = valueRoot,
    };
}

// The classes of the values whose objects are the SVG DOM's own, by PrSvgDomKind. A point's object is a DOMPoint.
constexpr PrJsHostClass kValueClasses[] = {
    valueClass("SVGNumber"),
    valueClass("SVGLength"),
    valueClass("SVGAngle"),
    valueClass("SVGTransform"),
    valueClass("SVGPreserveAspectRatio"),
};
static_assert(countOf(kValueClasses) == PrSvgDomKind_PreserveAspectRatio + 1);

// Returns the object of a value, or null for none, and releases the caller's reference.
PrJsValue valueObject(PrJsRealm* realm, PrSvgDomValue* PR_NULLABLE value) {
    if (value == nullptr)
        return prJsNull();
    PrJsObject* object = nullptr;
    if (prSvgDomValueKind(value) == PrSvgDomKind_Point)
        object = prDomJsPointReflecting(realm, prSvgDomValueReflected(value));
    else
        object = prJsWrap(realm, &kValueClasses[prSvgDomValueKind(value)], value);
    prSvgDomValueRelease(value);
    return prJsObjectValue(object);
}

PrSvgDomValue* PR_NULLABLE valueThis(PrJsCall* call, PrSvgDomKind kind) {
    return static_cast<PrSvgDomValue*>(prJsCallThisHandle(call, &kValueClasses[kind]));
}

PrSvgDomList* listOf(void* handle) {
    return static_cast<PrSvgDomList*>(handle);
}

// Writes item `index` of a list (SVG2/types.html#TermListInterface): its object, or its string.
bool listIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    PrSvgDomList* list = listOf(handle);
    if (prSvgDomListKind(list) == PrSvgDomKind_String) {
        PrStringView item = {};
        if (prSvgDomListString(list, index, &item) != PrStatus_Ok)
            return false;
        *out = text(realm, item);
        return true;
    }
    PrSvgDomValue* item = nullptr;
    if (prSvgDomListItem(list, index, &item) != PrStatus_Ok)
        return false;
    *out = valueObject(realm, item);
    return true;
}

bool listIndexSet(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue value);

constexpr PrJsHostClass listClass(PrStringView name) {
    return {
        .name = name,
        .retainFn = [](void* handle) { prSvgDomListRetain(listOf(handle)); },
        .releaseFn = [](void* handle) { prSvgDomListRelease(listOf(handle)); },
        .rootFn = [](void* handle) { return elementRoot(prSvgDomListElement(listOf(handle))); },
        .indexFn = listIndex,
        .indexSetFn = listIndexSet,
    };
}

constexpr PrJsHostClass kNumberListClass = listClass("SVGNumberList");
constexpr PrJsHostClass kLengthListClass = listClass("SVGLengthList");
constexpr PrJsHostClass kTransformListClass = listClass("SVGTransformList");
constexpr PrJsHostClass kPointListClass = listClass("SVGPointList");
constexpr PrJsHostClass kStringListClass = listClass("SVGStringList");

// The class of a list of each kind of item.
const PrJsHostClass* listClassOf(PrSvgDomKind kind) {
    switch (kind) {
        case PrSvgDomKind_Number: return &kNumberListClass;
        case PrSvgDomKind_Length: return &kLengthListClass;
        case PrSvgDomKind_Transform: return &kTransformListClass;
        case PrSvgDomKind_Point: return &kPointListClass;
        default: return &kStringListClass;
    }
}

// Returns the object of a list, and releases the caller's reference.
PrJsValue listObject(PrJsRealm* realm, PrSvgDomList* list) {
    PrJsObject* object = prJsWrap(realm, listClassOf(prSvgDomListKind(list)), list);
    prSvgDomListRelease(list);
    return prJsObjectValue(object);
}

// ---------------------------------------------------------------------------------------------------------------------
// The elements

// The SVG element that the call's `this` is, a wrapper of `hostClass` or a class derived from it, or null after
// throwing.
PrSvgElement* PR_NULLABLE svgThis(PrJsCall* call, const PrJsHostClass* hostClass) {
    void* handle = prJsCallThisHandle(call, hostClass);
    return handle != nullptr ? prSvgElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// The class of an SVG element's wrapper, by its interface (kElementClasses).
const PrJsHostClass* elementClass(uint32_t index);

// TimeEvent's class, which derives from the DOM's Event class (jsDerivedClass).
constexpr PrJsHostClass kTimeEventClass = jsDerivedClass(kDomJsEventClass, &kDomJsEventClass, "TimeEvent");

PrSvgElement* PR_NULLABLE svgThis(void* PR_NULLABLE, PrJsCall* call, SvgClass svgClass) {
    return svgThis(call, elementClass(svgClass));
}

// The wrapper of an element, or null for none.
PrJsValue elementValue(PrSvgJs* binding, PrDomElement* PR_NULLABLE element) {
    if (element == nullptr)
        return prJsNull();
    return prJsObjectValue(prDomJsWrap(binding->dom, prDomElementAsEventTarget(element)));
}

PrJsValue svgValue(PrSvgJs* binding, PrSvgElement* PR_NULLABLE element) {
    return elementValue(binding, element != nullptr ? prSvgElementAsElement(element) : nullptr);
}

// The object that the call's `this`, an element's wrapper, keeps for its member `name`, which `create` makes at the
// first read.
template <typename Create>
PrJsValue sameObject(PrSvgJs* binding, PrJsCall* call, PrStringView name, Create create) {
    PrJsHeap* heap = prJsRealmHeap(binding->realm);
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsObject* members = prJsValueObject(prJsWrapperInternal(wrapper, kInternalMembers));
    if (members == nullptr) {
        members = prJsObjectCreateInheriting(heap, nullptr);
        prJsWrapperSetInternal(wrapper, kInternalMembers, prJsObjectValue(members));
    }
    PrJsValue value = prJsObjectOwnProperty(heap, members, name);
    if (prJsValueIsUndefined(value)) {
        value = create();
        prJsObjectDefine(heap, members, name, value, PrJsAttribute_Writable);
    }
    return value;
}

// The value type of the attribute that a member of each type reflects.
PrSvgValueType valueTypeOf(AnimatedType type, const Member& member) {
    bool pair = member.part != 0;
    switch (type) {
        case AnimatedType_Boolean: return PrSvgValueType_Boolean;
        case AnimatedType_Enumeration:
            return member.attribute == PrSvgAttribute_Orient ? PrSvgValueType_Orient : PrSvgValueType_Enumeration;
        case AnimatedType_Integer: return pair ? PrSvgValueType_IntegerPair : PrSvgValueType_Integer;
        case AnimatedType_Number: return pair ? PrSvgValueType_NumberPair : PrSvgValueType_Number;
        case AnimatedType_String: return PrSvgValueType_String;
        case AnimatedType_Length: return PrSvgValueType_Length;
        case AnimatedType_Angle: return PrSvgValueType_Orient;
        case AnimatedType_Rect: return PrSvgValueType_Rect;
        case AnimatedType_PreserveAspectRatio: return PrSvgValueType_PreserveAspectRatio;
        case AnimatedType_NumberList: return PrSvgValueType_NumberList;
        case AnimatedType_LengthList: return PrSvgValueType_LengthList;
        case AnimatedType_TransformList: return PrSvgValueType_TransformList;
        case AnimatedType_StringList: return PrSvgValueType_StringList;
        default: return PrSvgValueType_PointList;
    }
}

// The getter of an element's member, the same object at each read. A member of an attribute that the element does not
// read as the member's type is undefined.
bool memberGet(PrSvgJs* binding, PrJsCall* call, uint32_t index, AnimatedType type) {
    PrSvgElement* element = svgThis(call, elementClass(PrSvgInterface_Element));
    if (element == nullptr)
        return false;
    const Member& member = kMembers[index];
    if (prSvgElementAttributeType(element, member.attribute) != valueTypeOf(type, member))
        return prJsCallReturn(call, prJsUndefined());
    return prJsCallReturn(call, sameObject(binding, call, member.name, [&] {
        if (type == AnimatedType_StringList || type == AnimatedType_PointList) {
            PrSvgDomKind kind = type == AnimatedType_StringList ? PrSvgDomKind_String : PrSvgDomKind_Point;
            bool animated = index == SvgMember_animatedPoints;
            return listObject(binding->realm, prSvgDomListCreate(element, member.attribute, kind, animated));
        }
        Animated* animated = allocZeroed<Animated>();
        prDomNodeRetain(prSvgElementAsNode(element));
        *animated = {.element = element, .references = 1, .attribute = member.attribute, .part = member.part};
        PrJsObject* object = prJsWrap(binding->realm, &kAnimatedClasses[type], animated);
        animatedRelease(animated);
        return prJsObjectValue(object);
    }));
}

template <uint32_t Index, AnimatedType Type>
bool member(void* PR_NULLABLE context, PrJsCall* call) {
    return memberGet(bindingOf(context), call, Index, Type);
}

#define PR_SVG_MEMBER(name, type) jsAttribute(#name, member<SvgMember_##name, AnimatedType_##type>)

// ---------------------------------------------------------------------------------------------------------------------
// SVGAnimatedBoolean, SVGAnimatedEnumeration, SVGAnimatedInteger, SVGAnimatedNumber and SVGAnimatedString, whose
// baseVal and animVal are values

PrSvgLayer layerOf(bool animVal) {
    return animVal ? PrSvgLayer_Animated : PrSvgLayer_Base;
}

Animated* PR_NULLABLE animatedThis(PrJsCall* call, AnimatedType type) {
    return static_cast<Animated*>(prJsCallThisHandle(call, &kAnimatedClasses[type]));
}

template <bool AnimVal>
bool booleanGet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_Boolean);
    if (animated == nullptr)
        return false;
    bool value = false;
    prSvgElementGetBoolean(animated->element, animated->attribute, layerOf(AnimVal), &value);
    return prJsCallReturn(call, prJsBool(value));
}

bool booleanSet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_Boolean);
    if (animated == nullptr)
        return false;
    bool value = prJsValueToBoolean(prJsCallArg(call, 0));
    return statusResult(call, prSvgElementSetBoolean(animated->element, animated->attribute, value));
}

// The values of an enumeration are its interface's constants, which the C enumerations take. A keyword that a C
// enumeration adds after them has no constant: it reflects as unknown, and cannot be set.
uint8_t lastConstant(const Animated* animated) {
    return animated->attribute == PrSvgAttribute_EdgeMode ? uint8_t(PrSvgEdgeMode_None) : uint8_t(255);
}

template <bool AnimVal>
bool enumerationGet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_Enumeration);
    if (animated == nullptr)
        return false;
    uint8_t value = 0;
    prSvgElementGetEnumeration(animated->element, animated->attribute, layerOf(AnimVal), &value);
    return prJsCallReturn(call, prJsNumber(value <= lastConstant(animated) ? value : 0));
}

bool enumerationSet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_Enumeration);
    uint16_t value = 0;
    if (animated == nullptr || !toUnsignedShort(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    if (value == 0 || value > lastConstant(animated))
        return throwStatus(prJsCallRealm(call), PrStatus_InvalidData);
    return statusResult(call, prSvgElementSetEnumeration(animated->element, animated->attribute, uint8_t(value)));
}

template <bool AnimVal>
bool integerGet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_Integer);
    if (animated == nullptr)
        return false;
    int32_t values[2] = {};
    if (animated->part == 0)
        prSvgElementGetInteger(animated->element, animated->attribute, layerOf(AnimVal), &values[0]);
    else
        prSvgElementGetIntegerPair(animated->element, animated->attribute, layerOf(AnimVal), values);
    return prJsCallReturn(call, prJsNumber(values[animated->part == 2 ? 1 : 0]));
}

bool integerSet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_Integer);
    int32_t value = 0;
    if (animated == nullptr || !toLong(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    if (animated->part == 0)
        return statusResult(call, prSvgElementSetInteger(animated->element, animated->attribute, value));
    // A number of a pair keeps the other.
    int32_t pair[2] = {};
    prSvgElementGetIntegerPair(animated->element, animated->attribute, PrSvgLayer_Base, pair);
    pair[animated->part - 1] = value;
    return statusResult(call, prSvgElementSetIntegerPair(animated->element, animated->attribute, pair[0], pair[1]));
}

template <bool AnimVal>
bool numberGet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_Number);
    if (animated == nullptr)
        return false;
    float values[2] = {};
    if (animated->part == 0)
        prSvgElementGetNumber(animated->element, animated->attribute, layerOf(AnimVal), &values[0]);
    else
        prSvgElementGetNumberPair(animated->element, animated->attribute, layerOf(AnimVal), values);
    return prJsCallReturn(call, prJsNumber(double(values[animated->part == 2 ? 1 : 0])));
}

bool numberSet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_Number);
    float value = 0;
    if (animated == nullptr || !argFloat(call, 0, &value))
        return false;
    if (animated->part == 0)
        return statusResult(call, prSvgElementSetNumber(animated->element, animated->attribute, value));
    float pair[2] = {};
    prSvgElementGetNumberPair(animated->element, animated->attribute, PrSvgLayer_Base, pair);
    pair[animated->part - 1] = value;
    return statusResult(call, prSvgElementSetNumberPair(animated->element, animated->attribute, pair[0], pair[1]));
}

template <bool AnimVal>
bool stringGet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_String);
    if (animated == nullptr)
        return false;
    PrStringView value = prSvgElementGetString(animated->element, animated->attribute, layerOf(AnimVal));
    return prJsCallReturn(call, text(prJsCallRealm(call), value));
}

bool stringSet(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, AnimatedType_String);
    PrStringView value = {};
    if (animated == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    return statusResult(call, prSvgElementSetString(animated->element, animated->attribute, value));
}

#define PR_SVG_ANIMATED_SCALAR(get, set) jsAttribute("baseVal", get<false>, set), jsAttribute("animVal", get<true>)

constexpr PrJsMember kAnimatedBooleanMembers[] = {PR_SVG_ANIMATED_SCALAR(booleanGet, booleanSet)};
constexpr PrJsMember kAnimatedEnumerationMembers[] = {PR_SVG_ANIMATED_SCALAR(enumerationGet, enumerationSet)};
constexpr PrJsMember kAnimatedIntegerMembers[] = {PR_SVG_ANIMATED_SCALAR(integerGet, integerSet)};
constexpr PrJsMember kAnimatedNumberMembers[] = {PR_SVG_ANIMATED_SCALAR(numberGet, numberSet)};
constexpr PrJsMember kAnimatedStringMembers[] = {PR_SVG_ANIMATED_SCALAR(stringGet, stringSet)};

#undef PR_SVG_ANIMATED_SCALAR

// ---------------------------------------------------------------------------------------------------------------------
// SVGAnimatedLength, SVGAnimatedAngle, SVGAnimatedRect, SVGAnimatedPreserveAspectRatio and the animated lists, whose
// baseVal and animVal are objects, each the same at every read

PrJsValue animatedObjectCreate(PrJsRealm* realm, const Animated* animated, AnimatedType type, bool animVal) {
    switch (type) {
        case AnimatedType_Length:
        case AnimatedType_Angle:
        case AnimatedType_PreserveAspectRatio: {
            PrSvgDomKind kind = PrSvgDomKind_PreserveAspectRatio;
            if (type != AnimatedType_PreserveAspectRatio)
                kind = type == AnimatedType_Length ? PrSvgDomKind_Length : PrSvgDomKind_Angle;
            return valueObject(realm, prSvgDomValueCreateReflecting(animated->element, animated->attribute, kind, animVal));
        }
        case AnimatedType_Rect: {
            PrDomReflected* rect = prSvgDomReflectRect(animated->element, animated->attribute, animVal);
            PrJsObject* object = prDomJsRectReflecting(realm, rect);
            rect->reflection->release(rect);
            return prJsObjectValue(object);
        }
        default: {
            PrSvgDomKind kind = PrSvgDomKind_Transform;
            if (type != AnimatedType_TransformList)
                kind = type == AnimatedType_NumberList ? PrSvgDomKind_Number : PrSvgDomKind_Length;
            return listObject(realm, prSvgDomListCreate(animated->element, animated->attribute, kind, animVal));
        }
    }
}

template <AnimatedType Type, bool AnimVal>
bool animatedObject(void* PR_NULLABLE, PrJsCall* call) {
    Animated* animated = animatedThis(call, Type);
    if (animated == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    uint32_t internal = AnimVal ? kInternalAnimVal : kInternalBaseVal;
    return prJsCallReturn(call, jsSameObject(wrapper, internal,
        [&](PrJsRealm* home) { return animatedObjectCreate(home, animated, Type, AnimVal); }));
}

#define PR_SVG_ANIMATED_OBJECT(type)                                                                                   \
    jsAttribute("baseVal", animatedObject<type, false>), jsAttribute("animVal", animatedObject<type, true>)

constexpr PrJsMember kAnimatedLengthMembers[] = {PR_SVG_ANIMATED_OBJECT(AnimatedType_Length)};
constexpr PrJsMember kAnimatedAngleMembers[] = {PR_SVG_ANIMATED_OBJECT(AnimatedType_Angle)};
constexpr PrJsMember kAnimatedRectMembers[] = {PR_SVG_ANIMATED_OBJECT(AnimatedType_Rect)};
constexpr PrJsMember kAnimatedPreserveAspectRatioMembers[] = {PR_SVG_ANIMATED_OBJECT(AnimatedType_PreserveAspectRatio)};
constexpr PrJsMember kAnimatedNumberListMembers[] = {PR_SVG_ANIMATED_OBJECT(AnimatedType_NumberList)};
constexpr PrJsMember kAnimatedLengthListMembers[] = {PR_SVG_ANIMATED_OBJECT(AnimatedType_LengthList)};
constexpr PrJsMember kAnimatedTransformListMembers[] = {PR_SVG_ANIMATED_OBJECT(AnimatedType_TransformList)};

#undef PR_SVG_ANIMATED_OBJECT

// ---------------------------------------------------------------------------------------------------------------------
// SVGNumber, SVGLength and SVGAngle (SVG2/types.html#InterfaceSVGNumber)

bool numberValue(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_Number);
    return value != nullptr && prJsCallReturn(call, prJsNumber(double(prSvgDomValueGet(value).number)));
}

bool setNumberValue(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_Number);
    PrSvgDomItem item = {};
    if (value == nullptr || !argFloat(call, 0, &item.number))
        return false;
    return statusResult(call, prSvgDomValueSet(value, &item));
}

template <PrSvgDomKind Kind>
bool unitType(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    return value != nullptr && prJsCallReturn(call, prJsNumber(prSvgDomValueUnitType(value)));
}

template <PrSvgDomKind Kind>
bool resolvedValue(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    return value != nullptr && prJsCallReturn(call, prJsNumber(double(prSvgDomValueResolved(value))));
}

template <PrSvgDomKind Kind>
bool setResolvedValue(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    float number = 0;
    return value != nullptr && argFloat(call, 0, &number) && statusResult(call, prSvgDomValueSetResolved(value, number));
}

template <PrSvgDomKind Kind>
bool specifiedValue(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    return value != nullptr && prJsCallReturn(call, prJsNumber(double(prSvgDomValueInSpecifiedUnits(value))));
}

template <PrSvgDomKind Kind>
bool setSpecifiedValue(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    float number = 0;
    return value != nullptr && argFloat(call, 0, &number) && statusResult(call, prSvgDomValueSetInSpecifiedUnits(value, number));
}

template <PrSvgDomKind Kind>
bool valueAsString(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    if (value == nullptr)
        return false;
    PrRawString string = prSvgDomValueAsString(value);
    PrJsValue converted = text(prJsCallRealm(call), prRawStringView(&string));
    prRawStringReset(&string);
    return prJsCallReturn(call, converted);
}

template <PrSvgDomKind Kind>
bool setValueAsString(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    PrStringView string = {};
    return value != nullptr && prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &string) &&
        statusResult(call, prSvgDomValueSetAsString(value, string));
}

template <PrSvgDomKind Kind>
bool newValueSpecifiedUnits(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    uint16_t unit = 0;
    float number = 0;
    if (value == nullptr || !toUnsignedShort(prJsCallRealm(call), prJsCallArg(call, 0), &unit) || !argFloat(call, 1, &number))
        return false;
    return statusResult(call, prSvgDomValueNewSpecifiedUnits(value, unit, number));
}

template <PrSvgDomKind Kind>
bool convertToSpecifiedUnits(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, Kind);
    uint16_t unit = 0;
    if (value == nullptr || !toUnsignedShort(prJsCallRealm(call), prJsCallArg(call, 0), &unit))
        return false;
    return statusResult(call, prSvgDomValueConvertToSpecifiedUnits(value, unit));
}

#define PR_SVG_UNIT_VALUE_MEMBERS(kind)                                                                                \
    jsAttribute("unitType", unitType<kind>), jsAttribute("value", resolvedValue<kind>, setResolvedValue<kind>),       \
        jsAttribute("valueInSpecifiedUnits", specifiedValue<kind>, setSpecifiedValue<kind>),                          \
        jsAttribute("valueAsString", valueAsString<kind>, setValueAsString<kind>),                                    \
        jsOperation("newValueSpecifiedUnits", 2, newValueSpecifiedUnits<kind>),                                       \
        jsOperation("convertToSpecifiedUnits", 1, convertToSpecifiedUnits<kind>)

constexpr PrJsMember kNumberMembers[] = {jsAttribute("value", numberValue, setNumberValue)};

constexpr PrJsMember kLengthMembers[] = {
    jsConstant("SVG_LENGTHTYPE_UNKNOWN", 0),
    jsConstant("SVG_LENGTHTYPE_NUMBER", 1),
    jsConstant("SVG_LENGTHTYPE_PERCENTAGE", 2),
    jsConstant("SVG_LENGTHTYPE_EMS", 3),
    jsConstant("SVG_LENGTHTYPE_EXS", 4),
    jsConstant("SVG_LENGTHTYPE_PX", 5),
    jsConstant("SVG_LENGTHTYPE_CM", 6),
    jsConstant("SVG_LENGTHTYPE_MM", 7),
    jsConstant("SVG_LENGTHTYPE_IN", 8),
    jsConstant("SVG_LENGTHTYPE_PT", 9),
    jsConstant("SVG_LENGTHTYPE_PC", 10),
    PR_SVG_UNIT_VALUE_MEMBERS(PrSvgDomKind_Length),
};

constexpr PrJsMember kAngleMembers[] = {
    jsConstant("SVG_ANGLETYPE_UNKNOWN", 0),
    jsConstant("SVG_ANGLETYPE_UNSPECIFIED", 1),
    jsConstant("SVG_ANGLETYPE_DEG", 2),
    jsConstant("SVG_ANGLETYPE_RAD", 3),
    jsConstant("SVG_ANGLETYPE_GRAD", 4),
    PR_SVG_UNIT_VALUE_MEMBERS(PrSvgDomKind_Angle),
};

#undef PR_SVG_UNIT_VALUE_MEMBERS

// ---------------------------------------------------------------------------------------------------------------------
// SVGPreserveAspectRatio and SVGTransform (SVG2/coords.html)

template <bool MeetOrSlice>
bool ratioValue(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_PreserveAspectRatio);
    if (value == nullptr)
        return false;
    PrSvgPreserveAspectRatio ratio = prSvgDomValueGet(value).ratio;
    return prJsCallReturn(call, prJsNumber(MeetOrSlice ? ratio.meetOrSlice : ratio.align));
}

template <bool MeetOrSlice>
bool setRatioValue(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_PreserveAspectRatio);
    uint16_t number = 0;
    if (value == nullptr || !toUnsignedShort(prJsCallRealm(call), prJsCallArg(call, 0), &number))
        return false;
    if (MeetOrSlice)
        return statusResult(call, prSvgDomValueSetMeetOrSlice(value, number));
    return statusResult(call, prSvgDomValueSetAlign(value, number));
}

constexpr PrJsMember kPreserveAspectRatioMembers[] = {
    jsConstant("SVG_PRESERVEASPECTRATIO_UNKNOWN", 0),
    jsConstant("SVG_PRESERVEASPECTRATIO_NONE", PrSvgAlign_None),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMINYMIN", PrSvgAlign_XMinYMin),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMIDYMIN", PrSvgAlign_XMidYMin),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMAXYMIN", PrSvgAlign_XMaxYMin),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMINYMID", PrSvgAlign_XMinYMid),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMIDYMID", PrSvgAlign_XMidYMid),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMAXYMID", PrSvgAlign_XMaxYMid),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMINYMAX", PrSvgAlign_XMinYMax),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMIDYMAX", PrSvgAlign_XMidYMax),
    jsConstant("SVG_PRESERVEASPECTRATIO_XMAXYMAX", PrSvgAlign_XMaxYMax),
    jsConstant("SVG_MEETORSLICE_UNKNOWN", 0),
    jsConstant("SVG_MEETORSLICE_MEET", PrSvgMeetOrSlice_Meet),
    jsConstant("SVG_MEETORSLICE_SLICE", PrSvgMeetOrSlice_Slice),
    jsAttribute("align", ratioValue<false>, setRatioValue<false>),
    jsAttribute("meetOrSlice", ratioValue<true>, setRatioValue<true>),
};

PrSvgDomItem transformItem(const PrSvgTransform& transform) {
    PrSvgDomItem item = {};
    item.transform = transform;
    return item;
}

bool transformType(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_Transform);
    return value != nullptr && prJsCallReturn(call, prJsNumber(prSvgDomValueGet(value).transform.type));
}

// The transform's matrix, which reflects it (SVG2/coords.html#__svg__SVGTransform__matrix).
bool transformMatrix(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_Transform);
    if (value == nullptr)
        return false;
    return prJsCallReturn(call,
        prJsObjectValue(prDomJsMatrixReflecting(prJsCallRealm(call), prSvgDomValueReflected(value))));
}

bool transformAngle(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_Transform);
    if (value == nullptr)
        return false;
    PrSvgTransform transform = prSvgDomValueGet(value).transform;
    return prJsCallReturn(call, prJsNumber(double(prSvgTransformAngle(&transform))));
}

// Reads an optional DOMMatrix2DInit argument as a transform.
bool argTransform(PrJsCall* call, uint32_t index, PrSvgDomItem* out) {
    PrDomMatrix matrix = prDomMatrixIdentity();
    if (!prDomJsMatrix2DInitRead(prJsCallRealm(call), prJsCallArg(call, index), &matrix))
        return false;
    *out = transformItem(prSvgTransformFromMatrix(matrix));
    return true;
}

bool setMatrix(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_Transform);
    PrSvgDomItem item = {};
    return value != nullptr && argTransform(call, 0, &item) && statusResult(call, prSvgDomValueSet(value, &item));
}

// setTranslate, setScale, setRotate, setSkewX and setSkewY, which take the transform's `Count` values.
template <PrSvgTransformType Type, uint32_t Count>
bool setTransform(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomValue* value = valueThis(call, PrSvgDomKind_Transform);
    if (value == nullptr)
        return false;
    PrSvgTransform transform = {.type = Type};
    for (uint32_t i = 0; i < Count; ++i) {
        if (!argFloat(call, i, &transform.values[i]))
            return false;
    }
    PrSvgDomItem item = transformItem(transform);
    return statusResult(call, prSvgDomValueSet(value, &item));
}

constexpr PrJsMember kTransformMembers[] = {
    jsConstant("SVG_TRANSFORM_UNKNOWN", 0),
    jsConstant("SVG_TRANSFORM_MATRIX", PrSvgTransformType_Matrix),
    jsConstant("SVG_TRANSFORM_TRANSLATE", PrSvgTransformType_Translate),
    jsConstant("SVG_TRANSFORM_SCALE", PrSvgTransformType_Scale),
    jsConstant("SVG_TRANSFORM_ROTATE", PrSvgTransformType_Rotate),
    jsConstant("SVG_TRANSFORM_SKEWX", PrSvgTransformType_SkewX),
    jsConstant("SVG_TRANSFORM_SKEWY", PrSvgTransformType_SkewY),
    jsAttribute("type", transformType),
    jsAttribute("matrix", transformMatrix),
    jsAttribute("angle", transformAngle),
    jsOperation("setMatrix", 0, setMatrix),
    jsOperation("setTranslate", 2, setTransform<PrSvgTransformType_Translate, 2>),
    jsOperation("setScale", 2, setTransform<PrSvgTransformType_Scale, 2>),
    jsOperation("setRotate", 3, setTransform<PrSvgTransformType_Rotate, 3>),
    jsOperation("setSkewX", 1, setTransform<PrSvgTransformType_SkewX, 1>),
    jsOperation("setSkewY", 1, setTransform<PrSvgTransformType_SkewY, 1>),
};

// ---------------------------------------------------------------------------------------------------------------------
// The list interfaces (SVG2/types.html#TermListInterface)

PrSvgDomList* PR_NULLABLE listThis(PrJsCall* call, PrSvgDomKind kind) {
    return static_cast<PrSvgDomList*>(prJsCallThisHandle(call, listClassOf(kind)));
}

// Returns the value of an item given to a method of a list of `kind`, with a reference for the caller, or null after
// throwing a TypeError for a value of the wrong type. The item of a point list is a DOMPoint: one that reflects a point
// value gives that value, and any other gives a new detached value of its point.
PrSvgDomValue* PR_NULLABLE givenItem(PrJsRealm* realm, PrSvgDomKind kind, PrJsValue input) {
    if (kind != PrSvgDomKind_Point) {
        PrSvgDomValue* given = static_cast<PrSvgDomValue*>(prJsValueHandle(input, &kValueClasses[kind]));
        if (given == nullptr) {
            typeError(realm, "The item is not of the list's type");
            return nullptr;
        }
        prSvgDomValueRetain(given);
        return given;
    }
    PrDomReflected* reflected = prDomJsReflectedFromValue(input);
    PrSvgDomValue* given = reflected != nullptr ? prSvgDomValueOfReflected(reflected) : nullptr;
    if (given != nullptr) {
        prSvgDomValueRetain(given);
        return given;
    }
    PrSvgDomItem item = {};
    if (!prDomJsPointFromValue(input, &item.point)) {
        typeError(realm, "The item is not a DOMPoint");
        return nullptr;
    }
    return prSvgDomValueCreate(PrSvgDomKind_Point, &item);
}

bool listIndexSet(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue value) {
    PrSvgDomList* list = listOf(handle);
    PrSvgDomKind kind = prSvgDomListKind(list);
    PrStatus status = PrStatus_Ok;
    if (kind == PrSvgDomKind_String) {
        PrStringView item = {};
        if (!prJsValueToString(realm, value, &item))
            return false;
        status = prSvgDomListReplaceString(list, item, index);
    } else {
        PrSvgDomValue* given = givenItem(realm, kind, value);
        if (given == nullptr)
            return false;
        PrSvgDomValue* item = nullptr;
        status = prSvgDomListReplace(list, given, index, &item);
        prSvgDomValueRelease(item);
        prSvgDomValueRelease(given);
    }
    return status == PrStatus_Ok || throwStatus(realm, status);
}

template <PrSvgDomKind Kind>
bool listLength(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomList* list = listThis(call, Kind);
    return list != nullptr && prJsCallReturn(call, prJsNumber(prSvgDomListLength(list)));
}

template <PrSvgDomKind Kind>
bool listClear(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomList* list = listThis(call, Kind);
    return list != nullptr && statusResult(call, prSvgDomListClear(list));
}

template <PrSvgDomKind Kind>
bool listGetItem(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomList* list = listThis(call, Kind);
    uint32_t index = 0;
    if (list == nullptr || !argUnsignedLong(call, 0, &index))
        return false;
    PrJsValue item = prJsUndefined();
    if (!listIndex(prJsCallRealm(call), list, index, &item))
        return throwStatus(prJsCallRealm(call), PrStatus_OutOfRange);
    return prJsCallReturn(call, item);
}

// The ways that a method puts an item in a list.
enum {
    Put_Initialize,
    Put_Insert,
    Put_Replace,
    Put_Append,
};
typedef uint8_t Put;

// initialize(newItem), insertItemBefore(newItem, index), replaceItem(newItem, index) and appendItem(newItem), which
// return the item that the list holds.
template <PrSvgDomKind Kind, Put How>
bool listPut(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrSvgDomList* list = listThis(call, Kind);
    if (list == nullptr)
        return false;
    bool indexed = How == Put_Insert || How == Put_Replace;
    uint32_t index = 0;
    if (Kind == PrSvgDomKind_String) {
        PrStringView item = {};
        if (!prJsValueToString(realm, prJsCallArg(call, 0), &item) || (indexed && !argUnsignedLong(call, 1, &index)))
            return false;
        PrStatus status = PrStatus_Ok;
        switch (How) {
            case Put_Initialize: status = prSvgDomListInitializeString(list, item); break;
            case Put_Insert: status = prSvgDomListInsertString(list, item, index); break;
            case Put_Replace: status = prSvgDomListReplaceString(list, item, index); break;
            default: status = prSvgDomListAppendString(list, item); break;
        }
        return statusResult(call, status, text(realm, item));
    }
    // The item converts as an argument, before the index does, and the steps copy a point once both are converted.
    if (indexed) {
        PrSvgDomValue* checked = givenItem(realm, Kind, prJsCallArg(call, 0));
        if (checked == nullptr)
            return false;
        prSvgDomValueRelease(checked);
        if (!argUnsignedLong(call, 1, &index))
            return false;
    }
    PrSvgDomValue* given = givenItem(realm, Kind, prJsCallArg(call, 0));
    if (given == nullptr)
        return false;
    PrSvgDomValue* item = nullptr;
    PrStatus status = PrStatus_Ok;
    switch (How) {
        case Put_Initialize: status = prSvgDomListInitialize(list, given, &item); break;
        case Put_Insert: status = prSvgDomListInsert(list, given, index, &item); break;
        case Put_Replace: status = prSvgDomListReplace(list, given, index, &item); break;
        default: status = prSvgDomListAppend(list, given, &item); break;
    }
    prSvgDomValueRelease(given);
    if (status != PrStatus_Ok)
        return throwStatus(realm, status);
    return prJsCallReturn(call, valueObject(realm, item));
}

template <PrSvgDomKind Kind>
bool listRemove(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrSvgDomList* list = listThis(call, Kind);
    uint32_t index = 0;
    if (list == nullptr || !argUnsignedLong(call, 0, &index))
        return false;
    if (Kind == PrSvgDomKind_String) {
        PrRawString removed = prRawStringNull();
        PrStatus status = prSvgDomListRemoveString(list, index, &removed);
        PrJsValue value = status == PrStatus_Ok ? text(realm, prRawStringView(&removed)) : prJsUndefined();
        prRawStringReset(&removed);
        return statusResult(call, status, value);
    }
    PrSvgDomValue* item = nullptr;
    PrStatus status = prSvgDomListRemove(list, index, &item);
    if (status != PrStatus_Ok)
        return throwStatus(realm, status);
    return prJsCallReturn(call, valueObject(realm, item));
}

#define PR_SVG_LIST_MEMBERS(kind)                                                                                      \
    jsAttribute("length", listLength<kind>), jsAttribute("numberOfItems", listLength<kind>),                         \
        jsOperation("clear", 0, listClear<kind>), jsOperation("initialize", 1, listPut<kind, Put_Initialize>),       \
        jsOperation("getItem", 1, listGetItem<kind>),                                                                 \
        jsOperation("insertItemBefore", 2, listPut<kind, Put_Insert>),                                                \
        jsOperation("replaceItem", 2, listPut<kind, Put_Replace>), jsOperation("removeItem", 1, listRemove<kind>),    \
        jsOperation("appendItem", 1, listPut<kind, Put_Append>)

// Returns a new, detached transform of a matrix
// (SVG2/coords.html#__svg__SVGTransformList__createSVGTransformFromMatrix).
bool createTransformFromMatrix(PrJsCall* call) {
    PrSvgDomItem item = {};
    if (!argTransform(call, 0, &item))
        return false;
    return prJsCallReturn(call, valueObject(prJsCallRealm(call), prSvgDomValueCreate(PrSvgDomKind_Transform, &item)));
}

bool listCreateTransformFromMatrix(void* PR_NULLABLE, PrJsCall* call) {
    return listThis(call, PrSvgDomKind_Transform) != nullptr && createTransformFromMatrix(call);
}

bool consolidate(void* PR_NULLABLE, PrJsCall* call) {
    PrSvgDomList* list = listThis(call, PrSvgDomKind_Transform);
    if (list == nullptr)
        return false;
    PrSvgDomValue* item = nullptr;
    PrStatus status = prSvgDomListConsolidate(list, &item);
    if (status != PrStatus_Ok)
        return throwStatus(prJsCallRealm(call), status);
    return prJsCallReturn(call, valueObject(prJsCallRealm(call), item));
}

constexpr PrJsMember kNumberListMembers[] = {PR_SVG_LIST_MEMBERS(PrSvgDomKind_Number)};
constexpr PrJsMember kLengthListMembers[] = {PR_SVG_LIST_MEMBERS(PrSvgDomKind_Length)};
constexpr PrJsMember kPointListMembers[] = {PR_SVG_LIST_MEMBERS(PrSvgDomKind_Point)};
constexpr PrJsMember kStringListMembers[] = {PR_SVG_LIST_MEMBERS(PrSvgDomKind_String)};
constexpr PrJsMember kTransformListMembers[] = {
    PR_SVG_LIST_MEMBERS(PrSvgDomKind_Transform),
    jsOperation("createSVGTransformFromMatrix", 0, listCreateTransformFromMatrix),
    jsOperation("consolidate", 0, consolidate),
};

#undef PR_SVG_LIST_MEMBERS

constexpr PrJsMember kUnitTypesMembers[] = {
    jsConstant("SVG_UNIT_TYPE_UNKNOWN", 0),
    jsConstant("SVG_UNIT_TYPE_USERSPACEONUSE", PrSvgUnits_UserSpaceOnUse),
    jsConstant("SVG_UNIT_TYPE_OBJECTBOUNDINGBOX", PrSvgUnits_ObjectBoundingBox),
};

// ---------------------------------------------------------------------------------------------------------------------
// SVGElement and SVGGraphicsElement (SVG2/types.html)

// ownerSVGElement, and viewportElement, the element that establishes the element's viewport, which is its nearest svg
// ancestor.
bool ownerSvgElement(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, PrSvgInterface_Element);
    return element != nullptr &&
        prJsCallReturn(call, svgValue(bindingOf(context), prSvgElementOwnerSvgElement(element)));
}

// getBBox(options) and its SVGBoundingBoxOptions (SVG2/types.html#__svg__SVGGraphicsElement__getBBox), whose members
// are read in lexicographic order.
bool getBBox(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_Graphics);
    if (element == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrSvgBoundingBoxOptions options = prSvgBoundingBoxOptionsDefault();
    PrJsValue settings = prJsCallArg(call, 0);
    bool present = false;
    if (!dictionary(realm, settings, &present))
        return false;
    if (present && (!memberBool(realm, settings, "clipped", false, &options.clipped) ||
            !memberBool(realm, settings, "fill", true, &options.fill) ||
            !memberBool(realm, settings, "markers", false, &options.markers) ||
            !memberBool(realm, settings, "stroke", false, &options.stroke)))
        return false;
    PrDomRect box = prSvgGraphicsElementGetBBox(element, &options);
    return prJsCallReturn(call, prJsObjectValue(prDomJsRect(bindingOf(context)->dom, box)));
}

// getCTM and getScreenCTM. A transform that cannot be found is null.
template <bool Screen>
bool getCtm(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_Graphics);
    if (element == nullptr)
        return false;
    PrDomMatrix matrix = prDomMatrixIdentity();
    bool found = Screen ? prSvgGraphicsElementGetScreenCtm(element, &matrix) : prSvgGraphicsElementGetCtm(element, &matrix);
    return prJsCallReturn(call, found ? prJsObjectValue(prDomJsMatrix(bindingOf(context)->dom, matrix)) : prJsNull());
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGGeometryElement (SVG2/types.html#InterfaceSVGGeometryElement)

// isPointInFill(point) and isPointInStroke(point), which throw an InvalidStateError for an element whose geometry
// cannot be computed.
template <bool Stroke>
bool isPointIn(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_Geometry);
    PrDomPoint point = {0, 0, 0, 1};
    if (element == nullptr || !prDomJsPointInitRead(prJsCallRealm(call), prJsCallArg(call, 0), &point))
        return false;
    bool inside = false;
    PrStatus status = PrStatus_Ok;
    if (Stroke)
        status = prSvgGeometryElementIsPointInStroke(element, point, &inside);
    else
        status = prSvgGeometryElementIsPointInFill(element, point, &inside);
    if (status != PrStatus_Ok)
        return domException(prJsCallRealm(call), "InvalidStateError");
    return prJsCallReturn(call, prJsBool(inside));
}

bool getTotalLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_Geometry);
    return element != nullptr && prJsCallReturn(call, prJsNumber(double(prSvgGeometryElementTotalLength(element))));
}

bool getPointAtLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_Geometry);
    float distance = 0;
    if (element == nullptr || !argFloat(call, 0, &distance))
        return false;
    PrDomPoint point = {0, 0, 0, 1};
    if (prSvgGeometryElementGetPointAtLength(element, distance, &point) != PrStatus_Ok)
        return domException(prJsCallRealm(call), "InvalidStateError");
    return prJsCallReturn(call, prJsObjectValue(prDomJsPoint(bindingOf(context)->dom, point)));
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGTextContentElement (SVG2/text.html#InterfaceSVGTextContentElement), whose methods throw an IndexSizeError for a
// character that is not there

bool getNumberOfChars(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_TextContent);
    return element != nullptr && prJsCallReturn(call, prJsNumber(prSvgTextContentElementGetNumberOfChars(element)));
}

bool getComputedTextLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_TextContent);
    return element != nullptr &&
        prJsCallReturn(call, prJsNumber(double(prSvgTextContentElementGetComputedTextLength(element))));
}

bool indexSize(PrJsCall* call) {
    return domException(prJsCallRealm(call), "IndexSizeError");
}

bool getSubStringLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_TextContent);
    uint32_t first = 0;
    uint32_t count = 0;
    if (element == nullptr || !argUnsignedLong(call, 0, &first) || !argUnsignedLong(call, 1, &count))
        return false;
    float length = 0;
    if (prSvgTextContentElementGetSubStringLength(element, first, count, &length) != PrStatus_Ok)
        return indexSize(call);
    return prJsCallReturn(call, prJsNumber(double(length)));
}

// getStartPositionOfChar(charnum) and getEndPositionOfChar(charnum).
template <bool End>
bool getPositionOfChar(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_TextContent);
    uint32_t index = 0;
    if (element == nullptr || !argUnsignedLong(call, 0, &index))
        return false;
    PrDomPoint point = {0, 0, 0, 1};
    PrStatus status = PrStatus_Ok;
    if (End)
        status = prSvgTextContentElementGetEndPositionOfChar(element, index, &point);
    else
        status = prSvgTextContentElementGetStartPositionOfChar(element, index, &point);
    if (status != PrStatus_Ok)
        return indexSize(call);
    return prJsCallReturn(call, prJsObjectValue(prDomJsPoint(bindingOf(context)->dom, point)));
}

bool getExtentOfChar(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_TextContent);
    uint32_t index = 0;
    if (element == nullptr || !argUnsignedLong(call, 0, &index))
        return false;
    PrDomRect rect = {};
    if (prSvgTextContentElementGetExtentOfChar(element, index, &rect) != PrStatus_Ok)
        return indexSize(call);
    return prJsCallReturn(call, prJsObjectValue(prDomJsRect(bindingOf(context)->dom, rect)));
}

bool getRotationOfChar(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_TextContent);
    uint32_t index = 0;
    if (element == nullptr || !argUnsignedLong(call, 0, &index))
        return false;
    float rotation = 0;
    if (prSvgTextContentElementGetRotationOfChar(element, index, &rotation) != PrStatus_Ok)
        return indexSize(call);
    return prJsCallReturn(call, prJsNumber(double(rotation)));
}

bool getCharNumAtPosition(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_TextContent);
    PrDomPoint point = {0, 0, 0, 1};
    if (element == nullptr || !prDomJsPointInitRead(prJsCallRealm(call), prJsCallArg(call, 0), &point))
        return false;
    return prJsCallReturn(call, prJsNumber(prSvgTextContentElementGetCharNumAtPosition(element, point)));
}

bool selectSubString(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, SvgClass_TextContent);
    uint32_t index = 0;
    uint32_t count = 0;
    if (element == nullptr || !argUnsignedLong(call, 0, &index) || !argUnsignedLong(call, 1, &count))
        return false;
    if (prSvgTextContentElementSelectSubString(element, index, count) != PrStatus_Ok)
        return indexSize(call);
    return prJsCallReturn(call, prJsUndefined());
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGSVGElement (SVG2/struct.html#InterfaceSVGSVGElement)

PrSvgElement* PR_NULLABLE svgElementThis(void* PR_NULLABLE context, PrJsCall* call) {
    return svgThis(context, call, PrSvgInterface_Svg);
}

// The factories of a new, detached number, length, angle, point or transform
// (SVG2/struct.html#__svg__SVGSVGElement__createSVGNumber).
template <PrSvgDomKind Kind>
bool createValue(void* PR_NULLABLE context, PrJsCall* call) {
    if (svgElementThis(context, call) == nullptr)
        return false;
    PrSvgDomItem item = {};
    switch (Kind) {
        case PrSvgDomKind_Length: item.length = {.value = 0, .unit = PrCssUnit_Number}; break;
        case PrSvgDomKind_Angle: item.angle = {.value = 0, .unit = PrCssUnit_Number}; break;
        case PrSvgDomKind_Point: item.point = {0, 0, 0, 1}; break;
        case PrSvgDomKind_Transform: item = transformItem(prSvgTransformFromMatrix(prDomMatrixIdentity())); break;
        default: break;
    }
    return prJsCallReturn(call, valueObject(prJsCallRealm(call), prSvgDomValueCreate(Kind, &item)));
}

bool createMatrix(void* PR_NULLABLE context, PrJsCall* call) {
    return svgElementThis(context, call) != nullptr &&
        prJsCallReturn(call, prJsObjectValue(prDomJsMatrix(bindingOf(context)->dom, prDomMatrixIdentity())));
}

bool createRect(void* PR_NULLABLE context, PrJsCall* call) {
    return svgElementThis(context, call) != nullptr &&
        prJsCallReturn(call, prJsObjectValue(prDomJsRect(bindingOf(context)->dom, PrDomRect{})));
}

bool svgCreateTransformFromMatrix(void* PR_NULLABLE context, PrJsCall* call) {
    return svgElementThis(context, call) != nullptr && createTransformFromMatrix(call);
}

template <bool Unpause>
bool pauseAnimations(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    if (svg == nullptr)
        return false;
    if (Unpause)
        prSvgSvgElementUnpauseAnimations(svg);
    else
        prSvgSvgElementPauseAnimations(svg);
    return prJsCallReturn(call, prJsUndefined());
}

bool animationsPaused(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    return svg != nullptr && prJsCallReturn(call, prJsBool(prSvgSvgElementAnimationsPaused(svg)));
}

bool svgGetCurrentTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    return svg != nullptr && prJsCallReturn(call, prJsNumber(double(prSvgSvgElementGetCurrentTime(svg))));
}

bool svgSetCurrentTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    float seconds = 0;
    if (svg == nullptr || !argFloat(call, 0, &seconds))
        return false;
    prSvgSvgElementSetCurrentTime(svg, seconds);
    return prJsCallReturn(call, prJsUndefined());
}

// currentScale, the scale of the element's magnification and panning transform
// (SVG2/struct.html#__svg__SVGSVGElement__currentScale).
bool currentScale(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    return svg != nullptr && prJsCallReturn(call, prJsNumber(double(prSvgElementCurrentScale(svg))));
}

bool setCurrentScale(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    float scale = 0;
    if (svg == nullptr || !argFloat(call, 0, &scale))
        return false;
    prSvgElementSetCurrentScale(svg, scale);
    return prJsCallReturn(call, prJsUndefined());
}

// currentTranslate, the same point at each read.
bool currentTranslate(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    if (svg == nullptr)
        return false;
    PrSvgJs* binding = bindingOf(context);
    return prJsCallReturn(call, sameObject(binding, call, "currentTranslate", [&] {
        PrDomReflected* translate = prSvgDomReflectCurrentTranslate(svg);
        PrJsObject* point = prDomJsPointReflecting(binding->realm, translate);
        translate->reflection->release(translate);
        return prJsObjectValue(point);
    }));
}

// checkIntersection(element, rect) and checkEnclosure(element, rect).
template <bool Enclosure>
bool checkHit(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    if (svg == nullptr)
        return false;
    void* handle = prJsValueHandle(prJsCallArg(call, 0), elementClass(PrSvgInterface_Element));
    PrSvgElement* element = handle != nullptr ? prSvgElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (element == nullptr)
        return typeError(prJsCallRealm(call), "The element is not an SVGElement");
    PrDomRect rect = {};
    if (!prDomJsRectFromValue(prJsCallArg(call, 1), &rect))
        return typeError(prJsCallRealm(call), "The rect is not a DOMRectReadOnly");
    return prJsCallReturn(call, prJsBool(prSvgSvgElementCheckHit(svg, element, rect, Enclosure)));
}

// getIntersectionList(rect, referenceElement) and getEnclosureList(rect, referenceElement), as a static NodeList.
template <bool Enclosure>
bool hitList(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgJs* binding = bindingOf(context);
    PrSvgElement* svg = svgElementThis(context, call);
    if (svg == nullptr)
        return false;
    PrDomRect rect = {};
    if (!prDomJsRectFromValue(prJsCallArg(call, 0), &rect))
        return typeError(prJsCallRealm(call), "The rect is not a DOMRectReadOnly");
    PrSvgElement* reference = nullptr;
    PrJsValue referenceValue = prJsCallArg(call, 1);
    if (!prJsValueIsNull(referenceValue)) {
        void* handle = prJsValueHandle(referenceValue, elementClass(PrSvgInterface_Element));
        reference = handle != nullptr ? prSvgElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
        if (reference == nullptr)
            return typeError(prJsCallRealm(call), "The reference element is not an SVGElement");
    }
    PrDomNodeList* list = prDomNodeListCreate();
    prSvgSvgElementGetHitList(svg, rect, reference, Enclosure, list);
    PrJsObject* nodes = prDomJsWrapNodeList(binding->dom, list, prSvgElementAsNode(svg), nullptr);
    return prJsCallReturn(call, prJsObjectValue(nodes));
}

// deselectAll(), which empties the selection of the element's document.
bool deselectAll(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    if (svg == nullptr)
        return false;
    if (PrDomDocument* document = prDomNodeOwnerDocument(prSvgElementAsNode(svg)))
        prDomSelectionRemoveAllRanges(prDomDocumentSelection(document));
    return prJsCallReturn(call, prJsUndefined());
}

// getElementById(elementId): the first element in the element's subtree whose ID is `elementId`.
bool svgGetElementById(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* svg = svgElementThis(context, call);
    PrStringView id = {};
    if (svg == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &id))
        return false;
    PrDomElement* found = prDomNodeGetElementById(prSvgElementAsNode(svg), id);
    return prJsCallReturn(call, elementValue(bindingOf(context), found));
}

// suspendRedraw(maxWaitMilliseconds), unsuspendRedraw(suspendHandleID), unsuspendRedrawAll() and forceRedraw(), which
// do nothing (SVG2/struct.html#__svg__SVGSVGElement__suspendRedraw). suspendRedraw returns 1.
template <uint32_t Arguments, bool Suspend>
bool redraw(void* PR_NULLABLE context, PrJsCall* call) {
    uint32_t number = 0;
    if (svgElementThis(context, call) == nullptr || (Arguments == 1 && !argUnsignedLong(call, 0, &number)))
        return false;
    return prJsCallReturn(call, Suspend ? prJsNumber(1) : prJsUndefined());
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGPathData (svg-paths/#InterfaceSVGPathData)

// The command as an SVGPathSegment: its letter as the type, and its arguments as the values.
PrJsValue segmentOf(PrJsRealm* realm, const PrPathDataCommand& command) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* segment = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    char letter = command.letter;
    prJsObjectDefine(heap, segment, "type", text(realm, PrStringView{&letter, 1}), PrJsAttribute_All);
    PrJsObject* values = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < prPathDataArgumentCount(command.letter); ++i)
        prJsArrayPush(values, prJsNumber(double(command.arguments[i])));
    prJsObjectDefine(heap, segment, "values", prJsObjectValue(values), PrJsAttribute_All);
    return prJsObjectValue(segment);
}

bool pathThis(void* PR_NULLABLE context, PrJsCall* call, PrDomElement** out) {
    PrSvgElement* path = svgThis(context, call, PrSvgInterface_Path);
    *out = path != nullptr ? prSvgElementAsElement(path) : nullptr;
    return path != nullptr;
}

// getPathData(settings), whose SVGPathDataSettings may ask for the normalized segments.
bool getPathData(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomElement* path = nullptr;
    bool present = false;
    bool normalize = false;
    PrJsValue settings = prJsCallArg(call, 0);
    if (!pathThis(context, call, &path) || !dictionary(realm, settings, &present) ||
            (present && !memberBool(realm, settings, "normalize", false, &normalize)))
        return false;
    RawArray<PrPathDataCommand> commands = {};
    commands.resize(prSvgDomPathData(path, normalize, nullptr, 0));
    prSvgDomPathData(path, normalize, commands.data, commands.count);
    PrJsObject* segments = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < commands.count; ++i)
        prJsArrayPush(segments, segmentOf(realm, commands.data[i]));
    commands.reset();
    return prJsCallReturn(call, prJsObjectValue(segments));
}

// The SVGPathSegments of a sequence, as setPathData reads them: each a dictionary whose type and values are required.
struct ReadSegments {
    PrJsRealm* realm;
    RawArray<PrRawString> types;
    RawArray<uint32_t> ends;                // the end of each segment's values in `values`
    RawArray<double> values;
};

bool readSegmentValue(void* PR_NULLABLE context, PrJsValue value) {
    ReadSegments* read = static_cast<ReadSegments*>(context);
    float number = 0;
    if (!toUnrestrictedFloat(read->realm, value, &number))
        return false;
    read->values.push(double(number));
    return true;
}

bool readSegment(void* PR_NULLABLE context, PrJsValue segment) {
    ReadSegments* read = static_cast<ReadSegments*>(context);
    PrJsRealm* realm = read->realm;
    bool present = false;
    PrJsValue type = prJsUndefined();
    PrJsValue values = prJsUndefined();
    if (!dictionary(realm, segment, &present) || (present && !prJsValueProperty(realm, segment, "type", &type)))
        return false;
    PrStringView letters = {};
    if (prJsValueIsUndefined(type))
        return typeError(realm, "An SVGPathSegment has a type and values");
    if (!prJsValueToString(realm, type, &letters))
        return false;
    read->types.push(prRawStringCopy(letters));
    if (!prJsValueProperty(realm, segment, "values", &values))
        return false;
    if (prJsValueIsUndefined(values))
        return typeError(realm, "An SVGPathSegment has a type and values");
    if (!prJsValueSequence(realm, values, readSegmentValue, read))
        return false;
    read->ends.push(read->values.count);
    return true;
}

// setPathData(pathData).
bool setPathData(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* path = nullptr;
    if (!pathThis(context, call, &path))
        return false;
    ReadSegments read = {.realm = prJsCallRealm(call), .types = {}, .ends = {}, .values = {}};
    bool ok = prJsValueSequence(read.realm, prJsCallArg(call, 0), readSegment, &read);
    PrStatus status = PrStatus_Ok;
    if (ok) {
        RawArray<PrSvgPathSegment> segments = {};
        for (uint32_t i = 0; i < read.ends.count; ++i) {
            uint32_t start = i == 0 ? 0 : read.ends.data[i - 1];
            segments.push({
                .type = prRawStringView(&read.types.data[i]),
                .values = read.values.data + start,
                .count = read.ends.data[i] - start,
            });
        }
        status = prSvgDomSetPathData(path, segments.data, segments.count);
        segments.reset();
    }
    for (uint32_t i = 0; i < read.types.count; ++i)
        prRawStringReset(&read.types.data[i]);
    read.types.reset();
    read.ends.reset();
    read.values.reset();
    if (!ok)
        return false;
    return status == PrStatus_Ok ? prJsCallReturn(call, prJsUndefined()) : webIdlJsThrowStatus(call, status);
}

// getPathSegmentAtLength(distance): the segment that the point `distance` along the path is on, or null.
bool getPathSegmentAtLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* path = nullptr;
    float distance = 0;
    if (!pathThis(context, call, &path) || !toUnrestrictedFloat(prJsCallRealm(call), prJsCallArg(call, 0), &distance))
        return false;
    PrPathDataCommand command = {};
    if (!prSvgDomPathSegmentAtLength(path, distance, &command))
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, segmentOf(prJsCallRealm(call), command));
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGStyleElement (SVG2/styling.html#InterfaceSVGStyleElement), whose sheet is LinkStyle's
// (cssom-1/#the-linkstyle-interface)

bool styleSheet(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* style = svgThis(context, call, PrSvgInterface_Style);
    if (style == nullptr)
        return false;
    return prJsCallReturn(call,
        prCssJsStyleSheet(bindingOf(context)->css, prCssElementSheet(prSvgElementAsElement(style))));
}

// disabled, which is the sheet's: false without one, where setting it does nothing (html/#dom-style-disabled).
bool styleDisabled(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* style = svgThis(context, call, PrSvgInterface_Style);
    if (style == nullptr)
        return false;
    PrCssStyleSheet* sheet = prCssElementSheet(prSvgElementAsElement(style));
    return prJsCallReturn(call, prJsBool(sheet != nullptr && prCssStyleSheetDisabled(sheet)));
}

bool setStyleDisabled(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* style = svgThis(context, call, PrSvgInterface_Style);
    if (style == nullptr)
        return false;
    if (PrCssStyleSheet* sheet = prCssElementSheet(prSvgElementAsElement(style)))
        prCssStyleSheetSetDisabled(sheet, prJsValueToBoolean(prJsCallArg(call, 0)));
    return prJsCallReturn(call, prJsUndefined());
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGMarkerElement and the filter primitives

// setOrientToAuto() and setOrientToAngle(angle) (SVG2/painting.html#__svg__SVGMarkerElement__setOrientToAuto).
bool setOrientToAuto(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* marker = svgThis(context, call, PrSvgInterface_Marker);
    if (marker == nullptr)
        return false;
    prSvgElementSetEnumeration(marker, PrSvgAttribute_Orient, PrSvgOrient_Auto);
    return prJsCallReturn(call, prJsUndefined());
}

bool setOrientToAngle(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* marker = svgThis(context, call, PrSvgInterface_Marker);
    if (marker == nullptr)
        return false;
    PrSvgDomValue* angle = static_cast<PrSvgDomValue*>(
        prJsValueHandle(prJsCallArg(call, 0), &kValueClasses[PrSvgDomKind_Angle]));
    if (angle == nullptr)
        return typeError(prJsCallRealm(call), "The value is not an SVGAngle");
    prSvgElementSetAngle(marker, PrSvgAttribute_Orient, prSvgDomValueGet(angle).angle);
    return prJsCallReturn(call, prJsUndefined());
}

// setStdDeviation(stdDeviationX, stdDeviationY) of feGaussianBlur and feDropShadow
// (filter-effects-1/#dom-svgfegaussianblurelement-setstddeviation).
bool setStdDeviation(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* element = svgThis(context, call, PrSvgInterface_Element);
    float x = 0;
    float y = 0;
    if (element == nullptr || !argFloat(call, 0, &x) || !argFloat(call, 1, &y))
        return false;
    prSvgElementSetNumberPair(element, PrSvgAttribute_StdDeviation, x, y);
    return prJsCallReturn(call, prJsUndefined());
}

// ---------------------------------------------------------------------------------------------------------------------
// SVGAnimationElement and TimeEvent (svg-animations/#IDL)

PrSvgElement* PR_NULLABLE animationThis(void* PR_NULLABLE context, PrJsCall* call) {
    return svgThis(context, call, SvgClass_Animation);
}

bool targetElement(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* animation = animationThis(context, call);
    if (animation == nullptr)
        return false;
    return prJsCallReturn(call, svgValue(bindingOf(context), prSvgAnimationElementTargetElement(animation)));
}

// getStartTime(), which throws an InvalidStateError for an animation with no current interval.
bool getStartTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* animation = animationThis(context, call);
    if (animation == nullptr)
        return false;
    float time = 0;
    if (prSvgAnimationElementGetStartTime(animation, &time) != PrStatus_Ok)
        return domException(prJsCallRealm(call), "InvalidStateError");
    return prJsCallReturn(call, prJsNumber(double(time)));
}

bool animationGetCurrentTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* animation = animationThis(context, call);
    return animation != nullptr &&
        prJsCallReturn(call, prJsNumber(double(prSvgAnimationElementGetCurrentTime(animation))));
}

// getSimpleDuration(), which throws a NotSupportedError for an indefinite simple duration.
bool getSimpleDuration(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* animation = animationThis(context, call);
    if (animation == nullptr)
        return false;
    float duration = 0;
    if (prSvgAnimationElementGetSimpleDuration(animation, &duration) != PrStatus_Ok)
        return domException(prJsCallRealm(call), "NotSupportedError");
    return prJsCallReturn(call, prJsNumber(double(duration)));
}

// beginElement(), beginElementAt(offset), endElement() and endElementAt(offset).
template <bool End, bool At>
bool beginOrEndElement(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgElement* animation = animationThis(context, call);
    float offset = 0;
    if (animation == nullptr || (At && !argFloat(call, 0, &offset)))
        return false;
    if (End)
        prSvgAnimationElementEndElementAt(animation, offset);
    else
        prSvgAnimationElementBeginElementAt(animation, offset);
    return prJsCallReturn(call, prJsUndefined());
}

PrSvgTimeEvent* PR_NULLABLE timeEventThis(void* PR_NULLABLE, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kTimeEventClass);
    return handle != nullptr ? prSvgTimeEventFromEvent(static_cast<PrDomEvent*>(handle)) : nullptr;
}

bool timeEventDetail(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgTimeEvent* event = timeEventThis(context, call);
    return event != nullptr && prJsCallReturn(call, prJsNumber(prSvgTimeEventDetail(event)));
}

// The view of a time event is the window of the document that dispatches it. No such event names one.
bool timeEventView(void* PR_NULLABLE context, PrJsCall* call) {
    return timeEventThis(context, call) != nullptr && prJsCallReturn(call, prJsNull());
}

// initTimeEvent(typeArg, viewArg, detailArg), whose view and detail are optional. An event keeps no view.
bool initTimeEvent(void* PR_NULLABLE context, PrJsCall* call) {
    PrSvgTimeEvent* event = timeEventThis(context, call);
    PrStringView type = {};
    int32_t detail = 0;
    if (event == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &type))
        return false;
    PrJsValue detailValue = prJsCallArg(call, 2);
    if (!prJsValueIsUndefined(detailValue) && !toLong(prJsCallRealm(call), detailValue, &detail))
        return false;
    prSvgTimeEventInitTimeEvent(event, type, detail);
    return prJsCallReturn(call, prJsUndefined());
}

constexpr PrJsMember kTimeEventMembers[] = {
    jsAttribute("view", timeEventView),
    jsAttribute("detail", timeEventDetail),
    jsOperation("initTimeEvent", 1, initTimeEvent),
};

// ---------------------------------------------------------------------------------------------------------------------
// Document's rootElement (SVG2/struct.html#__svg__Document__rootElement): the document element if it is an svg element,
// and otherwise null.

bool rootElement(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsDocumentClass);
    PrDomDocument* document = handle != nullptr ? prDomDocumentQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (document == nullptr)
        return false;
    PrDomElement* root = prDomDocumentElement(document);
    PrSvgElement* svg = root != nullptr ? prSvgElementQuery(prDomElementAsEventTarget(root)) : nullptr;
    if (svg == nullptr || prSvgElementInterface(svg) != PrSvgInterface_Svg)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, elementValue(bindingOf(context), root));
}

constexpr PrJsMember kDocumentMembers[] = {jsAttribute("rootElement", rootElement)};

// ---------------------------------------------------------------------------------------------------------------------
// The element interfaces

// The traits of SVGAElement's interface, whose members reflect its attributes.
struct SvgAnchorInterface {
    static const PrJsHostClass* hostClass() { return elementClass(PrSvgInterface_A); }
};

// The members of the mixins: SVGTests (SVG2/types.html#InterfaceSVGTests), SVGFitToViewBox
// (SVG2/types.html#InterfaceSVGFitToViewBox), SVGURIReference (SVG2/types.html#InterfaceSVGURIReference),
// SVGFilterPrimitiveStandardAttributes (filter-effects-1/#InterfaceSVGFilterPrimitiveStandardAttributes) and
// SVGAnimatedPoints (SVG2/shapes.html#InterfaceSVGAnimatedPoints).
#define PR_SVG_TESTS PR_SVG_MEMBER(requiredExtensions, StringList), PR_SVG_MEMBER(systemLanguage, StringList)
#define PR_SVG_FIT_TO_VIEW_BOX PR_SVG_MEMBER(viewBox, Rect), PR_SVG_MEMBER(preserveAspectRatio, PreserveAspectRatio)
#define PR_SVG_URI_REFERENCE PR_SVG_MEMBER(href, String)
#define PR_SVG_PLACED                                                                                                  \
    PR_SVG_MEMBER(x, Length), PR_SVG_MEMBER(y, Length), PR_SVG_MEMBER(width, Length), PR_SVG_MEMBER(height, Length)
#define PR_SVG_PRIMITIVE PR_SVG_PLACED, PR_SVG_MEMBER(result, String)
#define PR_SVG_ANIMATED_POINTS PR_SVG_MEMBER(points, PointList), PR_SVG_MEMBER(animatedPoints, PointList)

constexpr PrJsMember kElementMembers[] = {
    jsAttribute("ownerSVGElement", ownerSvgElement),
    jsAttribute("viewportElement", ownerSvgElement),
    PR_SVG_MEMBER(className, String),
};

constexpr PrJsMember kGraphicsMembers[] = {
    PR_SVG_MEMBER(transform, TransformList),
    jsOperation("getBBox", 0, getBBox),
    jsOperation("getCTM", 0, getCtm<false>),
    jsOperation("getScreenCTM", 0, getCtm<true>),
    PR_SVG_TESTS,
};

constexpr PrJsMember kGeometryMembers[] = {
    PR_SVG_MEMBER(pathLength, Number),
    jsOperation("isPointInFill", 0, isPointIn<false>),
    jsOperation("isPointInStroke", 0, isPointIn<true>),
    jsOperation("getTotalLength", 0, getTotalLength),
    jsOperation("getPointAtLength", 1, getPointAtLength),
};

constexpr PrJsMember kSvgMembers[] = {
    PR_SVG_PLACED,
    PR_SVG_FIT_TO_VIEW_BOX,
    jsOperation("createSVGNumber", 0, createValue<PrSvgDomKind_Number>),
    jsOperation("createSVGLength", 0, createValue<PrSvgDomKind_Length>),
    jsOperation("createSVGAngle", 0, createValue<PrSvgDomKind_Angle>),
    jsOperation("createSVGPoint", 0, createValue<PrSvgDomKind_Point>),
    jsOperation("createSVGMatrix", 0, createMatrix),
    jsOperation("createSVGRect", 0, createRect),
    jsOperation("createSVGTransform", 0, createValue<PrSvgDomKind_Transform>),
    jsOperation("createSVGTransformFromMatrix", 0, svgCreateTransformFromMatrix),
    jsOperation("pauseAnimations", 0, pauseAnimations<false>),
    jsOperation("unpauseAnimations", 0, pauseAnimations<true>),
    jsOperation("animationsPaused", 0, animationsPaused),
    jsOperation("getCurrentTime", 0, svgGetCurrentTime),
    jsOperation("setCurrentTime", 1, svgSetCurrentTime),
    jsAttribute("currentScale", currentScale, setCurrentScale),
    jsAttribute("currentTranslate", currentTranslate),
    jsOperation("getIntersectionList", 2, hitList<false>),
    jsOperation("getEnclosureList", 2, hitList<true>),
    jsOperation("checkIntersection", 2, checkHit<false>),
    jsOperation("checkEnclosure", 2, checkHit<true>),
    jsOperation("deselectAll", 0, deselectAll),
    jsOperation("getElementById", 1, svgGetElementById),
    jsOperation("suspendRedraw", 1, redraw<1, true>),
    jsOperation("unsuspendRedraw", 1, redraw<1, false>),
    jsOperation("unsuspendRedrawAll", 0, redraw<0, false>),
    jsOperation("forceRedraw", 0, redraw<0, false>),
};

constexpr PrJsMember kSymbolMembers[] = {PR_SVG_FIT_TO_VIEW_BOX};
constexpr PrJsMember kUseMembers[] = {PR_SVG_URI_REFERENCE, PR_SVG_PLACED};
constexpr PrJsMember kStyleMembers[] = {
    jsReflectStringMember<"type", "type">(),
    jsReflectStringMember<"media", "media">(),
    jsReflectStringMember<"title", "title">(),
    jsAttribute("disabled", styleDisabled, setStyleDisabled),
    jsAttribute("sheet", styleSheet),
};
constexpr PrJsMember kPathMembers[] = {
    jsOperation("getPathData", 0, getPathData),
    jsOperation("setPathData", 1, setPathData),
    jsOperation("getPathSegmentAtLength", 1, getPathSegmentAtLength),
};
constexpr PrJsMember kRectMembers[] = {PR_SVG_PLACED, PR_SVG_MEMBER(rx, Length), PR_SVG_MEMBER(ry, Length)};
constexpr PrJsMember kCircleMembers[] = {
    PR_SVG_MEMBER(cx, Length), PR_SVG_MEMBER(cy, Length), PR_SVG_MEMBER(r, Length),
};
constexpr PrJsMember kEllipseMembers[] = {
    PR_SVG_MEMBER(cx, Length), PR_SVG_MEMBER(cy, Length), PR_SVG_MEMBER(rx, Length), PR_SVG_MEMBER(ry, Length),
};
constexpr PrJsMember kLineMembers[] = {
    PR_SVG_MEMBER(x1, Length), PR_SVG_MEMBER(y1, Length), PR_SVG_MEMBER(x2, Length), PR_SVG_MEMBER(y2, Length),
};
constexpr PrJsMember kPolyMembers[] = {PR_SVG_ANIMATED_POINTS};

constexpr PrJsMember kTextContentMembers[] = {
    jsConstant("LENGTHADJUST_UNKNOWN", 0),
    jsConstant("LENGTHADJUST_SPACING", 1),
    jsConstant("LENGTHADJUST_SPACINGANDGLYPHS", 2),
    PR_SVG_MEMBER(textLength, Length),
    PR_SVG_MEMBER(lengthAdjust, Enumeration),
    jsOperation("getNumberOfChars", 0, getNumberOfChars),
    jsOperation("getComputedTextLength", 0, getComputedTextLength),
    jsOperation("getSubStringLength", 2, getSubStringLength),
    jsOperation("getStartPositionOfChar", 1, getPositionOfChar<false>),
    jsOperation("getEndPositionOfChar", 1, getPositionOfChar<true>),
    jsOperation("getExtentOfChar", 1, getExtentOfChar),
    jsOperation("getRotationOfChar", 1, getRotationOfChar),
    jsOperation("getCharNumAtPosition", 0, getCharNumAtPosition),
    jsOperation("selectSubString", 2, selectSubString),
};

constexpr PrJsMember kTextPositioningMembers[] = {
    PR_SVG_MEMBER(x, LengthList), PR_SVG_MEMBER(y, LengthList), PR_SVG_MEMBER(dx, LengthList),
    PR_SVG_MEMBER(dy, LengthList), PR_SVG_MEMBER(rotate, NumberList),
};

constexpr PrJsMember kTextPathMembers[] = {
    jsConstant("TEXTPATH_METHODTYPE_UNKNOWN", 0),
    jsConstant("TEXTPATH_METHODTYPE_ALIGN", 1),
    jsConstant("TEXTPATH_METHODTYPE_STRETCH", 2),
    jsConstant("TEXTPATH_SPACINGTYPE_UNKNOWN", 0),
    jsConstant("TEXTPATH_SPACINGTYPE_AUTO", 1),
    jsConstant("TEXTPATH_SPACINGTYPE_EXACT", 2),
    jsConstant("TEXTPATH_SIDETYPE_UNKNOWN", 0),
    jsConstant("TEXTPATH_SIDETYPE_LEFT", 1),
    jsConstant("TEXTPATH_SIDETYPE_RIGHT", 2),
    PR_SVG_MEMBER(startOffset, Length),
    PR_SVG_MEMBER(method, Enumeration),
    PR_SVG_MEMBER(spacing, Enumeration),
    PR_SVG_MEMBER(side, Enumeration),
    PR_SVG_URI_REFERENCE,
};

constexpr PrJsMember kImageMembers[] = {
    PR_SVG_PLACED,
    PR_SVG_MEMBER(preserveAspectRatio, PreserveAspectRatio),
    jsReflectNullableEnumeratedMember<"crossOrigin", "crossorigin", &kJsCorsSettings>(),
    PR_SVG_URI_REFERENCE,
};

constexpr PrJsMember kForeignObjectMembers[] = {PR_SVG_PLACED};

constexpr PrJsMember kMarkerMembers[] = {
    jsConstant("SVG_MARKERUNITS_UNKNOWN", 0),
    jsConstant("SVG_MARKERUNITS_USERSPACEONUSE", 1),
    jsConstant("SVG_MARKERUNITS_STROKEWIDTH", 2),
    jsConstant("SVG_MARKER_ORIENT_UNKNOWN", 0),
    jsConstant("SVG_MARKER_ORIENT_AUTO", 1),
    jsConstant("SVG_MARKER_ORIENT_ANGLE", 2),
    jsConstant("SVG_MARKER_ORIENT_AUTO_START_REVERSE", 3),
    PR_SVG_MEMBER(refX, Length),
    PR_SVG_MEMBER(refY, Length),
    PR_SVG_MEMBER(markerUnits, Enumeration),
    jsReflectStringMember<"orient", "orient">(),
    PR_SVG_MEMBER(markerWidth, Length),
    PR_SVG_MEMBER(markerHeight, Length),
    PR_SVG_MEMBER(orientType, Enumeration),
    PR_SVG_MEMBER(orientAngle, Angle),
    jsOperation("setOrientToAuto", 0, setOrientToAuto),
    jsOperation("setOrientToAngle", 1, setOrientToAngle),
    PR_SVG_FIT_TO_VIEW_BOX,
};

constexpr PrJsMember kGradientMembers[] = {
    jsConstant("SVG_SPREADMETHOD_UNKNOWN", 0),
    jsConstant("SVG_SPREADMETHOD_PAD", 1),
    jsConstant("SVG_SPREADMETHOD_REFLECT", 2),
    jsConstant("SVG_SPREADMETHOD_REPEAT", 3),
    PR_SVG_MEMBER(gradientUnits, Enumeration),
    PR_SVG_MEMBER(gradientTransform, TransformList),
    PR_SVG_MEMBER(spreadMethod, Enumeration),
    PR_SVG_URI_REFERENCE,
};

constexpr PrJsMember kLinearGradientMembers[] = {
    PR_SVG_MEMBER(x1, Length), PR_SVG_MEMBER(y1, Length), PR_SVG_MEMBER(x2, Length), PR_SVG_MEMBER(y2, Length),
};

constexpr PrJsMember kRadialGradientMembers[] = {
    PR_SVG_MEMBER(cx, Length), PR_SVG_MEMBER(cy, Length), PR_SVG_MEMBER(r, Length),
    PR_SVG_MEMBER(fx, Length), PR_SVG_MEMBER(fy, Length), PR_SVG_MEMBER(fr, Length),
};

constexpr PrJsMember kStopMembers[] = {PR_SVG_MEMBER(offset, Number)};

constexpr PrJsMember kPatternMembers[] = {
    PR_SVG_MEMBER(patternUnits, Enumeration),
    PR_SVG_MEMBER(patternContentUnits, Enumeration),
    PR_SVG_MEMBER(patternTransform, TransformList),
    PR_SVG_PLACED,
    PR_SVG_FIT_TO_VIEW_BOX,
    PR_SVG_URI_REFERENCE,
};

constexpr PrJsMember kScriptMembers[] = {
    jsReflectStringMember<"type", "type">(),
    jsReflectNullableEnumeratedMember<"crossOrigin", "crossorigin", &kJsCorsSettings>(),
    PR_SVG_URI_REFERENCE,
};

constexpr PrJsMember kAMembers[] = {
    PR_SVG_MEMBER(target, String),
    jsReflectStringMember<"download", "download">(),
    jsReflectUsvStringMember<"ping", "ping">(),
    jsReflectStringMember<"rel", "rel">(),
    jsReflectTokenListMember<"relList", "rel", kInternalRelList, SvgAnchorInterface, &kJsHyperlinkRel>(),
    jsReflectStringMember<"hreflang", "hreflang">(),
    jsReflectStringMember<"type", "type">(),
    jsReflectEnumeratedMember<"referrerPolicy", "referrerpolicy", &kJsReferrerPolicy>(),
    PR_SVG_URI_REFERENCE,
};

constexpr PrJsMember kViewMembers[] = {PR_SVG_FIT_TO_VIEW_BOX};

constexpr PrJsMember kFilterMembers[] = {
    PR_SVG_MEMBER(filterUnits, Enumeration), PR_SVG_MEMBER(primitiveUnits, Enumeration), PR_SVG_PLACED,
};

constexpr PrJsMember kFeBlendMembers[] = {
    jsConstant("SVG_FEBLEND_MODE_UNKNOWN", 0),
    jsConstant("SVG_FEBLEND_MODE_NORMAL", 1),
    jsConstant("SVG_FEBLEND_MODE_MULTIPLY", 2),
    jsConstant("SVG_FEBLEND_MODE_SCREEN", 3),
    jsConstant("SVG_FEBLEND_MODE_DARKEN", 4),
    jsConstant("SVG_FEBLEND_MODE_LIGHTEN", 5),
    jsConstant("SVG_FEBLEND_MODE_OVERLAY", 6),
    jsConstant("SVG_FEBLEND_MODE_COLOR_DODGE", 7),
    jsConstant("SVG_FEBLEND_MODE_COLOR_BURN", 8),
    jsConstant("SVG_FEBLEND_MODE_HARD_LIGHT", 9),
    jsConstant("SVG_FEBLEND_MODE_SOFT_LIGHT", 10),
    jsConstant("SVG_FEBLEND_MODE_DIFFERENCE", 11),
    jsConstant("SVG_FEBLEND_MODE_EXCLUSION", 12),
    jsConstant("SVG_FEBLEND_MODE_HUE", 13),
    jsConstant("SVG_FEBLEND_MODE_SATURATION", 14),
    jsConstant("SVG_FEBLEND_MODE_COLOR", 15),
    jsConstant("SVG_FEBLEND_MODE_LUMINOSITY", 16),
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(in2, String),
    PR_SVG_MEMBER(mode, Enumeration),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFeColorMatrixMembers[] = {
    jsConstant("SVG_FECOLORMATRIX_TYPE_UNKNOWN", 0),
    jsConstant("SVG_FECOLORMATRIX_TYPE_MATRIX", 1),
    jsConstant("SVG_FECOLORMATRIX_TYPE_SATURATE", 2),
    jsConstant("SVG_FECOLORMATRIX_TYPE_HUEROTATE", 3),
    jsConstant("SVG_FECOLORMATRIX_TYPE_LUMINANCETOALPHA", 4),
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(type, Enumeration),
    PR_SVG_MEMBER(values, NumberList),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFeComponentTransferMembers[] = {PR_SVG_MEMBER(in1, String), PR_SVG_PRIMITIVE};

constexpr PrJsMember kTransferFunctionMembers[] = {
    jsConstant("SVG_FECOMPONENTTRANSFER_TYPE_UNKNOWN", 0),
    jsConstant("SVG_FECOMPONENTTRANSFER_TYPE_IDENTITY", 1),
    jsConstant("SVG_FECOMPONENTTRANSFER_TYPE_TABLE", 2),
    jsConstant("SVG_FECOMPONENTTRANSFER_TYPE_DISCRETE", 3),
    jsConstant("SVG_FECOMPONENTTRANSFER_TYPE_LINEAR", 4),
    jsConstant("SVG_FECOMPONENTTRANSFER_TYPE_GAMMA", 5),
    PR_SVG_MEMBER(type, Enumeration),
    PR_SVG_MEMBER(tableValues, NumberList),
    PR_SVG_MEMBER(slope, Number),
    PR_SVG_MEMBER(intercept, Number),
    PR_SVG_MEMBER(amplitude, Number),
    PR_SVG_MEMBER(exponent, Number),
    PR_SVG_MEMBER(offset, Number),
};

constexpr PrJsMember kFeCompositeMembers[] = {
    jsConstant("SVG_FECOMPOSITE_OPERATOR_UNKNOWN", 0),
    jsConstant("SVG_FECOMPOSITE_OPERATOR_OVER", 1),
    jsConstant("SVG_FECOMPOSITE_OPERATOR_IN", 2),
    jsConstant("SVG_FECOMPOSITE_OPERATOR_OUT", 3),
    jsConstant("SVG_FECOMPOSITE_OPERATOR_ATOP", 4),
    jsConstant("SVG_FECOMPOSITE_OPERATOR_XOR", 5),
    jsConstant("SVG_FECOMPOSITE_OPERATOR_ARITHMETIC", 6),
    jsConstant("SVG_FECOMPOSITE_OPERATOR_LIGHTER", 7),
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(in2, String),
    PR_SVG_MEMBER(operator, Enumeration),
    PR_SVG_MEMBER(k1, Number),
    PR_SVG_MEMBER(k2, Number),
    PR_SVG_MEMBER(k3, Number),
    PR_SVG_MEMBER(k4, Number),
    PR_SVG_PRIMITIVE,
};

#define PR_SVG_EDGE_MODES                                                                                              \
    jsConstant("SVG_EDGEMODE_UNKNOWN", 0), jsConstant("SVG_EDGEMODE_DUPLICATE", 1),                                  \
        jsConstant("SVG_EDGEMODE_WRAP", 2), jsConstant("SVG_EDGEMODE_NONE", 3)

constexpr PrJsMember kFeConvolveMatrixMembers[] = {
    PR_SVG_EDGE_MODES,
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(orderX, Integer),
    PR_SVG_MEMBER(orderY, Integer),
    PR_SVG_MEMBER(kernelMatrix, NumberList),
    PR_SVG_MEMBER(divisor, Number),
    PR_SVG_MEMBER(bias, Number),
    PR_SVG_MEMBER(targetX, Integer),
    PR_SVG_MEMBER(targetY, Integer),
    PR_SVG_MEMBER(edgeMode, Enumeration),
    PR_SVG_MEMBER(kernelUnitLengthX, Number),
    PR_SVG_MEMBER(kernelUnitLengthY, Number),
    PR_SVG_MEMBER(preserveAlpha, Boolean),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFeDiffuseLightingMembers[] = {
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(surfaceScale, Number),
    PR_SVG_MEMBER(diffuseConstant, Number),
    PR_SVG_MEMBER(kernelUnitLengthX, Number),
    PR_SVG_MEMBER(kernelUnitLengthY, Number),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFeDistantLightMembers[] = {PR_SVG_MEMBER(azimuth, Number), PR_SVG_MEMBER(elevation, Number)};

constexpr PrJsMember kFePointLightMembers[] = {
    PR_SVG_MEMBER(x, Number), PR_SVG_MEMBER(y, Number), PR_SVG_MEMBER(z, Number),
};

constexpr PrJsMember kFeSpotLightMembers[] = {
    PR_SVG_MEMBER(x, Number),
    PR_SVG_MEMBER(y, Number),
    PR_SVG_MEMBER(z, Number),
    PR_SVG_MEMBER(pointsAtX, Number),
    PR_SVG_MEMBER(pointsAtY, Number),
    PR_SVG_MEMBER(pointsAtZ, Number),
    PR_SVG_MEMBER(specularExponent, Number),
    PR_SVG_MEMBER(limitingConeAngle, Number),
};

constexpr PrJsMember kFeDisplacementMapMembers[] = {
    jsConstant("SVG_CHANNEL_UNKNOWN", 0),
    jsConstant("SVG_CHANNEL_R", 1),
    jsConstant("SVG_CHANNEL_G", 2),
    jsConstant("SVG_CHANNEL_B", 3),
    jsConstant("SVG_CHANNEL_A", 4),
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(in2, String),
    PR_SVG_MEMBER(scale, Number),
    PR_SVG_MEMBER(xChannelSelector, Enumeration),
    PR_SVG_MEMBER(yChannelSelector, Enumeration),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFeDropShadowMembers[] = {
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(dx, Number),
    PR_SVG_MEMBER(dy, Number),
    PR_SVG_MEMBER(stdDeviationX, Number),
    PR_SVG_MEMBER(stdDeviationY, Number),
    jsOperation("setStdDeviation", 2, setStdDeviation),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFePrimitiveMembers[] = {PR_SVG_PRIMITIVE};

constexpr PrJsMember kFeGaussianBlurMembers[] = {
    PR_SVG_EDGE_MODES,
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(stdDeviationX, Number),
    PR_SVG_MEMBER(stdDeviationY, Number),
    PR_SVG_MEMBER(edgeMode, Enumeration),
    jsOperation("setStdDeviation", 2, setStdDeviation),
    PR_SVG_PRIMITIVE,
};

#undef PR_SVG_EDGE_MODES

constexpr PrJsMember kFeImageMembers[] = {
    PR_SVG_MEMBER(preserveAspectRatio, PreserveAspectRatio),
    PR_SVG_MEMBER(crossOrigin, String),
    PR_SVG_PRIMITIVE,
    PR_SVG_URI_REFERENCE,
};

constexpr PrJsMember kFeMergeNodeMembers[] = {PR_SVG_MEMBER(in1, String)};

constexpr PrJsMember kFeMorphologyMembers[] = {
    jsConstant("SVG_MORPHOLOGY_OPERATOR_UNKNOWN", 0),
    jsConstant("SVG_MORPHOLOGY_OPERATOR_ERODE", 1),
    jsConstant("SVG_MORPHOLOGY_OPERATOR_DILATE", 2),
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(operator, Enumeration),
    PR_SVG_MEMBER(radiusX, Number),
    PR_SVG_MEMBER(radiusY, Number),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFeOffsetMembers[] = {
    PR_SVG_MEMBER(in1, String), PR_SVG_MEMBER(dx, Number), PR_SVG_MEMBER(dy, Number), PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFeSpecularLightingMembers[] = {
    PR_SVG_MEMBER(in1, String),
    PR_SVG_MEMBER(surfaceScale, Number),
    PR_SVG_MEMBER(specularConstant, Number),
    PR_SVG_MEMBER(specularExponent, Number),
    PR_SVG_MEMBER(kernelUnitLengthX, Number),
    PR_SVG_MEMBER(kernelUnitLengthY, Number),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kFeTileMembers[] = {PR_SVG_MEMBER(in1, String), PR_SVG_PRIMITIVE};

constexpr PrJsMember kFeTurbulenceMembers[] = {
    jsConstant("SVG_TURBULENCE_TYPE_UNKNOWN", 0),
    jsConstant("SVG_TURBULENCE_TYPE_FRACTALNOISE", 1),
    jsConstant("SVG_TURBULENCE_TYPE_TURBULENCE", 2),
    jsConstant("SVG_STITCHTYPE_UNKNOWN", 0),
    jsConstant("SVG_STITCHTYPE_STITCH", 1),
    jsConstant("SVG_STITCHTYPE_NOSTITCH", 2),
    PR_SVG_MEMBER(baseFrequencyX, Number),
    PR_SVG_MEMBER(baseFrequencyY, Number),
    PR_SVG_MEMBER(numOctaves, Integer),
    PR_SVG_MEMBER(seed, Number),
    PR_SVG_MEMBER(stitchTiles, Enumeration),
    PR_SVG_MEMBER(type, Enumeration),
    PR_SVG_PRIMITIVE,
};

constexpr PrJsMember kClipPathMembers[] = {
    PR_SVG_MEMBER(clipPathUnits, Enumeration), PR_SVG_MEMBER(transform, TransformList),
};

constexpr PrJsMember kMaskMembers[] = {
    PR_SVG_MEMBER(maskUnits, Enumeration), PR_SVG_MEMBER(maskContentUnits, Enumeration), PR_SVG_PLACED,
};

constexpr PrJsMember kAnimationMembers[] = {
    jsAttribute("targetElement", targetElement),
    jsOperation("getStartTime", 0, getStartTime),
    jsOperation("getCurrentTime", 0, animationGetCurrentTime),
    jsOperation("getSimpleDuration", 0, getSimpleDuration),
    jsOperation("beginElement", 0, beginOrEndElement<false, false>),
    jsOperation("beginElementAt", 1, beginOrEndElement<false, true>),
    jsOperation("endElement", 0, beginOrEndElement<true, false>),
    jsOperation("endElementAt", 1, beginOrEndElement<true, true>),
    PR_SVG_TESTS,
};

constexpr PrJsMember kMPathMembers[] = {PR_SVG_URI_REFERENCE};

#undef PR_SVG_TESTS
#undef PR_SVG_FIT_TO_VIEW_BOX
#undef PR_SVG_URI_REFERENCE
#undef PR_SVG_PLACED
#undef PR_SVG_PRIMITIVE
#undef PR_SVG_ANIMATED_POINTS
#undef PR_SVG_MEMBER

// An element interface: its class's index, that of the class it derives from, or -1 for Element, and its members.
struct Interface {
    PrStringView name;
    SvgClass index;
    int32_t parent;
    const PrJsMember* PR_NULLABLE members;
    uint32_t memberCount;
};

#define PR_SVG_INTERFACE(name, index, parent, members) {name, index, parent, members, countOf(members)}
#define PR_SVG_INTERFACE_EMPTY(name, index, parent) {name, index, parent, nullptr, 0}

// The interfaces, each after the one it derives from.
constexpr Interface kInterfaces[] = {
    PR_SVG_INTERFACE("SVGElement", PrSvgInterface_Element, -1, kElementMembers),
    PR_SVG_INTERFACE("SVGGraphicsElement", SvgClass_Graphics, PrSvgInterface_Element, kGraphicsMembers),
    PR_SVG_INTERFACE("SVGGeometryElement", SvgClass_Geometry, SvgClass_Graphics, kGeometryMembers),
    PR_SVG_INTERFACE("SVGTextContentElement", SvgClass_TextContent, SvgClass_Graphics, kTextContentMembers),
    PR_SVG_INTERFACE("SVGTextPositioningElement", SvgClass_TextPositioning, SvgClass_TextContent,
        kTextPositioningMembers),
    PR_SVG_INTERFACE("SVGGradientElement", SvgClass_Gradient, PrSvgInterface_Element, kGradientMembers),
    PR_SVG_INTERFACE("SVGComponentTransferFunctionElement", SvgClass_TransferFunction, PrSvgInterface_Element,
        kTransferFunctionMembers),
    PR_SVG_INTERFACE("SVGAnimationElement", SvgClass_Animation, PrSvgInterface_Element, kAnimationMembers),
    PR_SVG_INTERFACE("SVGSVGElement", PrSvgInterface_Svg, SvgClass_Graphics, kSvgMembers),
    PR_SVG_INTERFACE_EMPTY("SVGGElement", PrSvgInterface_G, SvgClass_Graphics),
    PR_SVG_INTERFACE_EMPTY("SVGDefsElement", PrSvgInterface_Defs, SvgClass_Graphics),
    PR_SVG_INTERFACE_EMPTY("SVGDescElement", PrSvgInterface_Desc, PrSvgInterface_Element),
    PR_SVG_INTERFACE_EMPTY("SVGMetadataElement", PrSvgInterface_Metadata, PrSvgInterface_Element),
    PR_SVG_INTERFACE_EMPTY("SVGTitleElement", PrSvgInterface_Title, PrSvgInterface_Element),
    PR_SVG_INTERFACE("SVGSymbolElement", PrSvgInterface_Symbol, SvgClass_Graphics, kSymbolMembers),
    PR_SVG_INTERFACE("SVGUseElement", PrSvgInterface_Use, SvgClass_Graphics, kUseMembers),
    PR_SVG_INTERFACE_EMPTY("SVGSwitchElement", PrSvgInterface_Switch, SvgClass_Graphics),
    PR_SVG_INTERFACE("SVGStyleElement", PrSvgInterface_Style, PrSvgInterface_Element, kStyleMembers),
    PR_SVG_INTERFACE("SVGPathElement", PrSvgInterface_Path, SvgClass_Geometry, kPathMembers),
    PR_SVG_INTERFACE("SVGRectElement", PrSvgInterface_Rect, SvgClass_Geometry, kRectMembers),
    PR_SVG_INTERFACE("SVGCircleElement", PrSvgInterface_Circle, SvgClass_Geometry, kCircleMembers),
    PR_SVG_INTERFACE("SVGEllipseElement", PrSvgInterface_Ellipse, SvgClass_Geometry, kEllipseMembers),
    PR_SVG_INTERFACE("SVGLineElement", PrSvgInterface_Line, SvgClass_Geometry, kLineMembers),
    PR_SVG_INTERFACE("SVGPolylineElement", PrSvgInterface_Polyline, SvgClass_Geometry, kPolyMembers),
    PR_SVG_INTERFACE("SVGPolygonElement", PrSvgInterface_Polygon, SvgClass_Geometry, kPolyMembers),
    PR_SVG_INTERFACE_EMPTY("SVGTextElement", PrSvgInterface_Text, SvgClass_TextPositioning),
    PR_SVG_INTERFACE_EMPTY("SVGTSpanElement", PrSvgInterface_TSpan, SvgClass_TextPositioning),
    PR_SVG_INTERFACE("SVGTextPathElement", PrSvgInterface_TextPath, SvgClass_TextContent, kTextPathMembers),
    PR_SVG_INTERFACE("SVGImageElement", PrSvgInterface_Image, SvgClass_Graphics, kImageMembers),
    PR_SVG_INTERFACE("SVGForeignObjectElement", PrSvgInterface_ForeignObject, SvgClass_Graphics, kForeignObjectMembers),
    PR_SVG_INTERFACE("SVGMarkerElement", PrSvgInterface_Marker, PrSvgInterface_Element, kMarkerMembers),
    PR_SVG_INTERFACE("SVGLinearGradientElement", PrSvgInterface_LinearGradient, SvgClass_Gradient,
        kLinearGradientMembers),
    PR_SVG_INTERFACE("SVGRadialGradientElement", PrSvgInterface_RadialGradient, SvgClass_Gradient,
        kRadialGradientMembers),
    PR_SVG_INTERFACE("SVGStopElement", PrSvgInterface_Stop, PrSvgInterface_Element, kStopMembers),
    PR_SVG_INTERFACE("SVGPatternElement", PrSvgInterface_Pattern, PrSvgInterface_Element, kPatternMembers),
    PR_SVG_INTERFACE("SVGScriptElement", PrSvgInterface_Script, PrSvgInterface_Element, kScriptMembers),
    PR_SVG_INTERFACE("SVGAElement", PrSvgInterface_A, SvgClass_Graphics, kAMembers),
    PR_SVG_INTERFACE("SVGViewElement", PrSvgInterface_View, PrSvgInterface_Element, kViewMembers),
    PR_SVG_INTERFACE("SVGFilterElement", PrSvgInterface_Filter, PrSvgInterface_Element, kFilterMembers),
    PR_SVG_INTERFACE("SVGFEBlendElement", PrSvgInterface_FeBlend, PrSvgInterface_Element, kFeBlendMembers),
    PR_SVG_INTERFACE("SVGFEColorMatrixElement", PrSvgInterface_FeColorMatrix, PrSvgInterface_Element,
        kFeColorMatrixMembers),
    PR_SVG_INTERFACE("SVGFEComponentTransferElement", PrSvgInterface_FeComponentTransfer, PrSvgInterface_Element,
        kFeComponentTransferMembers),
    PR_SVG_INTERFACE("SVGFECompositeElement", PrSvgInterface_FeComposite, PrSvgInterface_Element, kFeCompositeMembers),
    PR_SVG_INTERFACE("SVGFEConvolveMatrixElement", PrSvgInterface_FeConvolveMatrix, PrSvgInterface_Element,
        kFeConvolveMatrixMembers),
    PR_SVG_INTERFACE("SVGFEDiffuseLightingElement", PrSvgInterface_FeDiffuseLighting, PrSvgInterface_Element,
        kFeDiffuseLightingMembers),
    PR_SVG_INTERFACE("SVGFEDisplacementMapElement", PrSvgInterface_FeDisplacementMap, PrSvgInterface_Element,
        kFeDisplacementMapMembers),
    PR_SVG_INTERFACE("SVGFEDistantLightElement", PrSvgInterface_FeDistantLight, PrSvgInterface_Element,
        kFeDistantLightMembers),
    PR_SVG_INTERFACE("SVGFEDropShadowElement", PrSvgInterface_FeDropShadow, PrSvgInterface_Element,
        kFeDropShadowMembers),
    PR_SVG_INTERFACE("SVGFEFloodElement", PrSvgInterface_FeFlood, PrSvgInterface_Element, kFePrimitiveMembers),
    PR_SVG_INTERFACE_EMPTY("SVGFEFuncAElement", PrSvgInterface_FeFuncA, SvgClass_TransferFunction),
    PR_SVG_INTERFACE_EMPTY("SVGFEFuncBElement", PrSvgInterface_FeFuncB, SvgClass_TransferFunction),
    PR_SVG_INTERFACE_EMPTY("SVGFEFuncGElement", PrSvgInterface_FeFuncG, SvgClass_TransferFunction),
    PR_SVG_INTERFACE_EMPTY("SVGFEFuncRElement", PrSvgInterface_FeFuncR, SvgClass_TransferFunction),
    PR_SVG_INTERFACE("SVGFEGaussianBlurElement", PrSvgInterface_FeGaussianBlur, PrSvgInterface_Element,
        kFeGaussianBlurMembers),
    PR_SVG_INTERFACE("SVGFEImageElement", PrSvgInterface_FeImage, PrSvgInterface_Element, kFeImageMembers),
    PR_SVG_INTERFACE("SVGFEMergeElement", PrSvgInterface_FeMerge, PrSvgInterface_Element, kFePrimitiveMembers),
    PR_SVG_INTERFACE("SVGFEMergeNodeElement", PrSvgInterface_FeMergeNode, PrSvgInterface_Element, kFeMergeNodeMembers),
    PR_SVG_INTERFACE("SVGFEMorphologyElement", PrSvgInterface_FeMorphology, PrSvgInterface_Element,
        kFeMorphologyMembers),
    PR_SVG_INTERFACE("SVGFEOffsetElement", PrSvgInterface_FeOffset, PrSvgInterface_Element, kFeOffsetMembers),
    PR_SVG_INTERFACE("SVGFEPointLightElement", PrSvgInterface_FePointLight, PrSvgInterface_Element,
        kFePointLightMembers),
    PR_SVG_INTERFACE("SVGFESpecularLightingElement", PrSvgInterface_FeSpecularLighting, PrSvgInterface_Element,
        kFeSpecularLightingMembers),
    PR_SVG_INTERFACE("SVGFESpotLightElement", PrSvgInterface_FeSpotLight, PrSvgInterface_Element, kFeSpotLightMembers),
    PR_SVG_INTERFACE("SVGFETileElement", PrSvgInterface_FeTile, PrSvgInterface_Element, kFeTileMembers),
    PR_SVG_INTERFACE("SVGFETurbulenceElement", PrSvgInterface_FeTurbulence, PrSvgInterface_Element,
        kFeTurbulenceMembers),
    PR_SVG_INTERFACE("SVGClipPathElement", PrSvgInterface_ClipPath, PrSvgInterface_Element, kClipPathMembers),
    PR_SVG_INTERFACE("SVGMaskElement", PrSvgInterface_Mask, PrSvgInterface_Element, kMaskMembers),
    PR_SVG_INTERFACE_EMPTY("SVGAnimateElement", PrSvgInterface_Animate, SvgClass_Animation),
    PR_SVG_INTERFACE_EMPTY("SVGSetElement", PrSvgInterface_Set, SvgClass_Animation),
    PR_SVG_INTERFACE_EMPTY("SVGAnimateMotionElement", PrSvgInterface_AnimateMotion, SvgClass_Animation),
    PR_SVG_INTERFACE_EMPTY("SVGAnimateTransformElement", PrSvgInterface_AnimateTransform, SvgClass_Animation),
    PR_SVG_INTERFACE("SVGMPathElement", PrSvgInterface_MPath, PrSvgInterface_Element, kMPathMembers),
};
static_assert(countOf(kInterfaces) == SvgClass_Count);

#undef PR_SVG_INTERFACE
#undef PR_SVG_INTERFACE_EMPTY

// The SVG DOM's types: their names, classes and members.
struct Type {
    PrStringView name;
    const PrJsHostClass* PR_NULLABLE hostClass;
    const PrJsMember* members;
    uint32_t memberCount;
    PrJsClassFlags flags;
};

#define PR_SVG_TYPE(hostClass, members, flags) {(hostClass).name, &(hostClass), members, countOf(members), flags}

constexpr Type kTypes[] = {
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_Boolean], kAnimatedBooleanMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_Enumeration], kAnimatedEnumerationMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_Integer], kAnimatedIntegerMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_Number], kAnimatedNumberMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_String], kAnimatedStringMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_Length], kAnimatedLengthMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_Angle], kAnimatedAngleMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_Rect], kAnimatedRectMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_PreserveAspectRatio], kAnimatedPreserveAspectRatioMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_NumberList], kAnimatedNumberListMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_LengthList], kAnimatedLengthListMembers, 0),
    PR_SVG_TYPE(kAnimatedClasses[AnimatedType_TransformList], kAnimatedTransformListMembers, 0),
    PR_SVG_TYPE(kValueClasses[PrSvgDomKind_Number], kNumberMembers, 0),
    PR_SVG_TYPE(kValueClasses[PrSvgDomKind_Length], kLengthMembers, 0),
    PR_SVG_TYPE(kValueClasses[PrSvgDomKind_Angle], kAngleMembers, 0),
    PR_SVG_TYPE(kValueClasses[PrSvgDomKind_Transform], kTransformMembers, 0),
    PR_SVG_TYPE(kValueClasses[PrSvgDomKind_PreserveAspectRatio], kPreserveAspectRatioMembers, 0),
    PR_SVG_TYPE(kNumberListClass, kNumberListMembers, 0),
    PR_SVG_TYPE(kLengthListClass, kLengthListMembers, 0),
    PR_SVG_TYPE(kTransformListClass, kTransformListMembers, 0),
    PR_SVG_TYPE(kPointListClass, kPointListMembers, 0),
    PR_SVG_TYPE(kStringListClass, kStringListMembers, 0),
};

#undef PR_SVG_TYPE

// The classes of SVG's elements, by interface, which derive from the DOM's Element class (jsDerivedClass). An element's
// class derives from its interface's parent, which kInterfaces lists before it.
struct SvgElementClasses {
    PrJsHostClass classes[SvgClass_Count];
};

constexpr SvgElementClasses svgElementClasses(const SvgElementClasses* table) {
    SvgElementClasses result = {};
    for (const Interface& interface : kInterfaces) {
        const PrJsHostClass* parent = interface.parent >= 0 ? &table->classes[interface.parent] : &kDomJsElementClass;
        result.classes[interface.index] = jsDerivedClass(kDomJsElementClass, parent, interface.name);
    }
    return result;
}

constexpr SvgElementClasses kElementClasses = svgElementClasses(&kElementClasses);

const PrJsHostClass* elementClass(uint32_t index) {
    return &kElementClasses.classes[index];
}

// The class of an SVG element's wrapper.
const PrJsHostClass* PR_NULLABLE classifyTarget(void* PR_NULLABLE, PrDomEventTarget* target, const PrJsHostClass* base) {
    (void)base;
    PrSvgElement* svg = prSvgElementQuery(target);
    return svg != nullptr ? elementClass(prSvgElementInterface(svg)) : nullptr;
}

const PrJsHostClass* PR_NULLABLE classifyEvent(void* PR_NULLABLE, PrDomEvent* event, const PrJsHostClass*) {
    return prSvgTimeEventFromEvent(event) != nullptr ? &kTimeEventClass : nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrSvgJs* prSvgJsCreate(PrDomJs* dom, PrCssJs* css) {
    PrSvgJs* binding = allocZeroed<PrSvgJs>();
    binding->dom = dom;
    binding->css = css;
    binding->realm = prDomJsRealm(dom);
    PrJsRealm* realm = binding->realm;
    for (const Type& type : kTypes) {
        const PrJsClassDesc desc = {
            .name = type.name,
            .hostClass = type.hostClass,
            .members = type.members,
            .memberCount = type.memberCount,
            .flags = type.flags,
        };
        prJsRealmDefineClass(realm, &desc, binding);
    }
    const PrJsClassDesc unitTypes = {
        .name = "SVGUnitTypes",
        .members = kUnitTypesMembers,
        .memberCount = countOf(kUnitTypesMembers),
    };
    prJsRealmDefineClass(realm, &unitTypes, binding);
    for (const Interface& interface : kInterfaces) {
        const PrJsHostClass* hostClass = elementClass(interface.index);
        const PrJsClassDesc desc = {
            .name = interface.name,
            .parent = hostClass->parent->name,
            .hostClass = hostClass,
            .members = interface.members,
            .memberCount = interface.memberCount,
        };
        prJsRealmDefineClass(realm, &desc, binding);
    }
    const PrJsClassDesc timeEvent = {
        .name = "TimeEvent",
        .parent = "Event",
        .hostClass = &kTimeEventClass,
        .members = kTimeEventMembers,
        .memberCount = countOf(kTimeEventMembers),
    };
    prJsRealmDefineClass(realm, &timeEvent, binding);
    const PrDomEventHandler animationHandlers[] = {
        PrDomEventHandler_onbegin,
        PrDomEventHandler_onend,
        PrDomEventHandler_onrepeat,
    };
    prDomJsDefineEventHandlers(dom, "SVGAnimationElement", animationHandlers, countOf(animationHandlers));
    jsExtendClass(realm, "Document", kDocumentMembers, binding);
    prDomJsAddTargetClassifier(dom, classifyTarget, nullptr);
    prDomJsAddEventClassifier(dom, classifyEvent, nullptr);
    return binding;
}

void prSvgJsDestroy(PrSvgJs* PR_NULLABLE binding) {
    prMemoryFree(binding);
}

PR_ASSUME_NONNULL_END
