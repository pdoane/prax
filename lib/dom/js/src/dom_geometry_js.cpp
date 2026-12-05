// The Geometry Interfaces in lib/js: points, rectangles, quadrilaterals and matrices, each in a read-only and a mutable
// interface, and DOMRectList. A point, a rectangle or a matrix is a value that its wrapper owns. A quadrilateral owns
// the DOMPoints of its corners, and a list the DOMRects of its rectangles, which it gives script each time.
//
// geometry-1 - https://drafts.fxtf.org/geometry-1/

#include "dom/js/src/dom_geometry_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/dom_geometry.h"
#include "pr/dom_js.h"
#include "pr/float.h"
#include "pr/js_binding.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/webidl_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

void freeHandle(void* handle) {
    prMemoryFree(handle);
}

// A value class: its handle is a value that the wrapper owns.
constexpr PrJsHostClass valueClass(PrStringView name, const PrJsHostClass* PR_NULLABLE parent) {
    return {.name = name, .parent = parent, .releaseFn = freeHandle};
}

constexpr PrJsHostClass kPointReadOnlyClass = valueClass("DOMPointReadOnly", nullptr);
constexpr PrJsHostClass kPointClass = valueClass("DOMPoint", &kPointReadOnlyClass);
constexpr PrJsHostClass kRectReadOnlyClass = valueClass("DOMRectReadOnly", nullptr);
constexpr PrJsHostClass kRectClass = valueClass("DOMRect", &kRectReadOnlyClass);
constexpr PrJsHostClass kMatrixReadOnlyClass = valueClass("DOMMatrixReadOnly", nullptr);
constexpr PrJsHostClass kMatrixClass = valueClass("DOMMatrix", &kMatrixReadOnlyClass);

// The classes of the objects that reflect a value that another module keeps (PrDomReflected), which is their handle,
// and whose prototypes are those of the classes they derive from.
constexpr PrJsHostClass reflectingClass(PrStringView name, const PrJsHostClass* parent) {
    return {
        .name = name,
        .parent = parent,
        .retainFn = [](void* handle) {
            PrDomReflected* reflected = static_cast<PrDomReflected*>(handle);
            reflected->reflection->retain(reflected);
        },
        .releaseFn = [](void* handle) {
            PrDomReflected* reflected = static_cast<PrDomReflected*>(handle);
            reflected->reflection->release(reflected);
        },
    };
}

constexpr PrJsHostClass kPointReflectingClass = reflectingClass("DOMPoint", &kPointClass);
constexpr PrJsHostClass kRectReflectingClass = reflectingClass("DOMRect", &kRectClass);
constexpr PrJsHostClass kMatrixReflectingClass = reflectingClass("DOMMatrix", &kMatrixClass);

// The value of the call's `this`, of `hostClass` or a class derived from it: the value that it owns, or the copy of the
// value that it reflects, which this reads first.
template <typename T>
T* PR_NULLABLE geometryThis(PrJsCall* call, const PrJsHostClass* hostClass, const PrJsHostClass* reflecting,
        T* (*part)(PrDomReflected*)) {
    void* handle = prJsCallThisHandle(call, hostClass);
    if (handle == nullptr)
        return nullptr;
    void* reflected = prJsValueHandle(prJsCallThis(call), reflecting);
    if (reflected == nullptr)
        return static_cast<T*>(handle);
    PrDomReflected* value = static_cast<PrDomReflected*>(reflected);
    value->reflection->read(value);
    return part(value);
}

// Stores the change that a call made to the value of its `this`, if `this` reflects one: a value that cannot change
// throws a NoModificationAllowedError, and keeps what it had.
bool commit(PrJsCall* call, const PrJsHostClass* reflecting) {
    void* handle = prJsValueHandle(prJsCallThis(call), reflecting);
    if (handle == nullptr)
        return true;
    PrDomReflected* reflected = static_cast<PrDomReflected*>(handle);
    if (reflected->reflection->write(reflected) == PrStatus_Ok)
        return true;
    reflected->reflection->read(reflected);
    return prWebIdlJsThrow(prJsCallRealm(call), "NoModificationAllowedError", "");
}

PrDomPoint* pointPart(PrDomReflected* reflected) {
    return &reflected->value.point;
}

PrDomRect* rectPart(PrDomReflected* reflected) {
    return &reflected->value.rect;
}

PrDomMatrix* matrixPart(PrDomReflected* reflected) {
    return &reflected->value.matrix;
}

// A list of objects that its wrapper keeps for script: a quadrilateral's corners, or a list's rectangles.
struct Held {
    uint32_t count;
    PrJsSlot items[];
};

Held* heldOf(void* handle) {
    return static_cast<Held*>(handle);
}

bool heldIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    (void)realm;
    Held* held = heldOf(handle);
    if (index >= held->count)
        return false;
    *out = held->items[index].value;
    return true;
}

void heldTrace(void* handle, PrJsTracer* tracer) {
    Held* held = heldOf(handle);
    for (uint32_t i = 0; i < held->count; ++i)
        prJsTracerVisit(tracer, held->items[i].value);
}

constexpr PrJsHostClass kQuadClass = {.name = "DOMQuad", .releaseFn = freeHandle, .traceFn = heldTrace};

constexpr PrJsHostClass kRectListClass = {
    .name = "DOMRectList",
    .releaseFn = freeHandle,
    .traceFn = heldTrace,
    .indexFn = heldIndex,
};

// Returns a new wrapper of `hostClass` that owns a copy of `value`.
template <typename T>
PrJsObject* wrapValue(PrJsRealm* realm, const PrJsHostClass* hostClass, const T& value) {
    T* handle = alloc<T>();
    *handle = value;
    return prJsWrap(realm, hostClass, handle);
}

// Returns a new wrapper of `hostClass` that holds `items`.
PrJsObject* wrapHeld(PrJsRealm* realm, const PrJsHostClass* hostClass, const PrJsValue* PR_NULLABLE items, uint32_t count) {
    Held* held = static_cast<Held*>(prMemoryAllocZeroed(sizeof(Held) + count * sizeof(PrJsSlot)));
    held->count = count;
    PrJsHeap* heap = prJsRealmHeap(realm);
    for (uint32_t i = 0; i < count; ++i)
        prJsSlotSet(heap, &held->items[i], items[i]);
    return prJsWrap(realm, hostClass, held);
}

bool resultObject(PrJsCall* call, PrJsObject* object) {
    return prJsCallReturn(call, prJsObjectValue(object));
}

bool typeError(PrJsCall* call, PrStringView message) {
    return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, message);
}

bool constructing(PrJsCall* call) {
    return prJsCallIsConstruct(call) || typeError(call, "a constructor must be called with new");
}

// An optional unrestricted double argument: its number, or `fallback` if it is undefined.
bool argNumber(PrJsCall* call, uint32_t index, double fallback, double* out) {
    *out = fallback;
    PrJsValue value = prJsCallArg(call, index);
    return prJsValueIsUndefined(value) || prJsValueToNumber(prJsCallRealm(call), value, out);
}

// A dictionary argument: true in `present` if it is an object, false if it is undefined or null, and a TypeError for
// any other value.
bool dictionary(PrJsRealm* realm, PrJsValue value, bool* present) {
    *present = false;
    if (prJsValueIsUndefined(value) || prJsValueIsNull(value))
        return true;
    if (prJsValueObject(value) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "the value is not a dictionary");
    *present = true;
    return true;
}

// A dictionary's member, as an unrestricted double: its number, or unchanged if the member is undefined, with whether
// it was given.
bool memberNumber(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, double* out, bool* given = nullptr) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    bool present = !prJsValueIsUndefined(value);
    if (given != nullptr)
        *given = present;
    return !present || prJsValueToNumber(realm, value, out);
}

PrJsObject* newObject(PrJsRealm* realm) {
    return prJsObjectCreateInheriting(prJsRealmHeap(realm), prJsRealmObjectPrototype(realm));
}

void setNumber(PrJsRealm* realm, PrJsObject* object, PrStringView name, double value) {
    prJsObjectDefine(prJsRealmHeap(realm), object, name, prJsNumber(value), PrJsAttribute_All);
}

// ---------------------------------------------------------------------------------------------------------------------
// Points (geometry-1/#DOMPoint)

PrDomPoint* PR_NULLABLE pointThis(PrJsCall* call, const PrJsHostClass* hostClass) {
    return geometryThis(call, hostClass, &kPointReflectingClass, pointPart);
}

// geometry-1/#dictdef-dompointinit, with its members read in lexicographic order.
bool pointFromInit(PrJsRealm* realm, PrJsValue value, PrDomPoint* out) {
    *out = {0, 0, 0, 1};
    bool present = false;
    return dictionary(realm, value, &present) &&
        (!present || (memberNumber(realm, value, "w", &out->w) && memberNumber(realm, value, "x", &out->x) &&
            memberNumber(realm, value, "y", &out->y) && memberNumber(realm, value, "z", &out->z)));
}

// geometry-1/#dom-dompointreadonly-dompointreadonly, of `HostClass`.
template <const PrJsHostClass* HostClass>
bool pointConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomPoint point;
    if (!constructing(call) || !argNumber(call, 0, 0, &point.x) || !argNumber(call, 1, 0, &point.y) ||
            !argNumber(call, 2, 0, &point.z) || !argNumber(call, 3, 1, &point.w))
        return false;
    return resultObject(call, wrapValue(prJsCallRealm(call), HostClass, point));
}

// geometry-1/#dom-dompointreadonly-frompoint, of `HostClass`.
template <const PrJsHostClass* HostClass>
bool pointFromPoint(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomPoint point;
    if (!pointFromInit(prJsCallRealm(call), prJsCallArg(call, 0), &point))
        return false;
    return resultObject(call, wrapValue(prJsCallRealm(call), HostClass, point));
}

// x, y, z and w, by their index in PrDomPoint.
template <uint32_t Index>
bool pointGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomPoint* point = pointThis(call, &kPointReadOnlyClass);
    return point != nullptr && prJsCallReturn(call, prJsNumber((&point->x)[Index]));
}

template <uint32_t Index>
bool pointSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomPoint* point = pointThis(call, &kPointClass);
    double value = 0;
    if (point == nullptr || !prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    (&point->x)[Index] = value;
    return commit(call, &kPointReflectingClass);
}

bool pointToJson(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomPoint* point = pointThis(call, &kPointReadOnlyClass);
    if (point == nullptr)
        return false;
    PrJsObject* object = newObject(realm);
    setNumber(realm, object, "x", point->x);
    setNumber(realm, object, "y", point->y);
    setNumber(realm, object, "z", point->z);
    setNumber(realm, object, "w", point->w);
    return resultObject(call, object);
}

// ---------------------------------------------------------------------------------------------------------------------
// Matrices (geometry-1/#DOMMatrix)

PrDomMatrix* PR_NULLABLE matrixThis(PrJsCall* call, const PrJsHostClass* hostClass) {
    return geometryThis(call, hostClass, &kMatrixReflectingClass, matrixPart);
}

// A 2D element and its alias, as DOMMatrix2DInit names them.
struct Aliased {
    PrStringView alias;
    PrStringView element;
    uint32_t index;        // into PrDomMatrix::m
    double fallback;       // the value of the identity matrix at `index`
};

constexpr Aliased kAliased[] = {
    {"a", "m11", 0, 1}, {"b", "m12", 1, 0}, {"c", "m21", 4, 0}, {"d", "m22", 5, 1}, {"e", "m41", 12, 0},
    {"f", "m42", 13, 0},
};

struct MatrixElement {
    PrStringView name;
    uint32_t index;
};

constexpr MatrixElement kElements3D[] = {
    {"m13", 2}, {"m14", 3}, {"m23", 6}, {"m24", 7}, {"m31", 8}, {"m32", 9}, {"m33", 10}, {"m34", 11}, {"m43", 14},
    {"m44", 15},
};

// Reads a DOMMatrix2DInit's 2D elements into `out`, which holds the identity matrix. Its members are read in Web IDL
// order, aliases before elements. Throws a TypeError if an alias and its element disagree.
bool matrix2DFromInit(PrJsRealm* realm, PrJsValue value, PrDomMatrix* out) {
    double aliases[6] = {};
    double elements[6] = {};
    bool aliasGiven[6] = {};
    bool elementGiven[6] = {};
    for (uint32_t i = 0; i < 6; ++i) {
        if (!memberNumber(realm, value, kAliased[i].alias, &aliases[i], &aliasGiven[i]))
            return false;
    }
    for (uint32_t i = 0; i < 6; ++i) {
        if (!memberNumber(realm, value, kAliased[i].element, &elements[i], &elementGiven[i]))
            return false;
    }
    for (uint32_t i = 0; i < 6; ++i) {
        if (aliasGiven[i] && elementGiven[i] && !prF64SameValueZero(aliases[i], elements[i]))
            return prJsThrowError(realm, PrJsErrorKind_TypeError, "an alias and its element disagree");
        double fallback = aliasGiven[i] ? aliases[i] : kAliased[i].fallback;
        out->m[kAliased[i].index] = elementGiven[i] ? elements[i] : fallback;
    }
    return true;
}

// The matrix that a DOMMatrixInit describes (geometry-1/#create-a-dommatrix-from-the-dictionary), after
// geometry-1/#matrix-validate-and-fixup. Throws a TypeError if an alias and its element disagree, or if is2D is true
// for a matrix with a 3D element that differs from the identity matrix.
bool matrixFromInit(PrJsRealm* realm, PrJsValue value, PrDomMatrix* out) {
    *out = prDomMatrixIdentity();
    bool present = false;
    if (!dictionary(realm, value, &present))
        return false;
    if (!present)
        return true;
    if (!matrix2DFromInit(realm, value, out))
        return false;
    PrJsValue is2DValue = prJsUndefined();
    if (!prJsValueProperty(realm, value, "is2D", &is2DValue))
        return false;
    bool flat = true;
    for (const MatrixElement& element : kElements3D) {
        if (!memberNumber(realm, value, element.name, &out->m[element.index]))
            return false;
        flat = flat && out->m[element.index] == prDomMatrixIdentity().m[element.index];
    }
    bool is2DGiven = !prJsValueIsUndefined(is2DValue);
    bool is2D = prJsValueToBoolean(is2DValue);
    if (is2DGiven && is2D && !flat)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "a 2D matrix has only the identity's 3D elements");
    out->is2D = is2DGiven ? is2D : flat;
    return true;
}

// The arguments of an operation, which each reads before it applies them, so that a read-only method can copy the
// matrix after its arguments convert.
struct Arguments {
    double n[6];
    PrDomMatrix matrix;
};

// Reads arguments 0 to `count`, each its default where it is undefined.
bool readNumbers(PrJsCall* call, const double* defaults, uint32_t count, Arguments* out) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!argNumber(call, i, defaults[i], &out->n[i]))
            return false;
    }
    return true;
}

template <uint32_t Count, int D0 = 0, int D1 = 0, int D2 = 0, int D3 = 0>
bool readDefaults(PrJsCall* call, Arguments* out) {
    constexpr double kDefaults[] = {D0, D1, D2, D3};
    return readNumbers(call, kDefaults, Count, out);
}

bool readScale(PrJsCall* call, Arguments* out) {
    constexpr double kDefaults[] = {1, 0, 1, 0, 0, 0};
    if (!readNumbers(call, kDefaults, 6, out))
        return false;
    if (prJsValueIsUndefined(prJsCallArg(call, 1)))
        out->n[1] = out->n[0];
    return true;
}

bool readRotate(PrJsCall* call, Arguments* out) {
    if (!readDefaults<3>(call, out))
        return false;
    if (prJsValueIsUndefined(prJsCallArg(call, 1)) && prJsValueIsUndefined(prJsCallArg(call, 2))) {
        out->n[2] = out->n[0];
        out->n[0] = 0;
    }
    return true;
}

bool readOther(PrJsCall* call, Arguments* out) {
    return matrixFromInit(prJsCallRealm(call), prJsCallArg(call, 0), &out->matrix);
}

bool readNothing(PrJsCall* call, Arguments* out) {
    (void)call;
    (void)out;
    return true;
}

struct Operation {
    bool (*read)(PrJsCall* call, Arguments* out);
    void (*apply)(PrDomMatrix* matrix, const Arguments* arguments);
};

enum {
    OperationKind_Translate,
    OperationKind_Scale,
    OperationKind_Scale3d,
    OperationKind_ScaleNonUniform,
    OperationKind_Rotate,
    OperationKind_RotateFromVector,
    OperationKind_RotateAxisAngle,
    OperationKind_SkewX,
    OperationKind_SkewY,
    OperationKind_Multiply,
    OperationKind_PreMultiply,
    OperationKind_FlipX,
    OperationKind_FlipY,
    OperationKind_Invert,
};
typedef uint8_t OperationKind;

void applyTranslate(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixTranslate(m, a->n[0], a->n[1], a->n[2]);
}

void applyScale(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixScale(m, a->n[0], a->n[1], a->n[2], a->n[3], a->n[4], a->n[5]);
}

void applyScale3d(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixScale(m, a->n[0], a->n[0], a->n[0], a->n[1], a->n[2], a->n[3]);
}

void applyScaleNonUniform(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixScale(m, a->n[0], a->n[1], 1, 0, 0, 0);
}

void applyRotate(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixRotate(m, a->n[0], a->n[1], a->n[2]);
}

void applyRotateFromVector(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixRotateFromVector(m, a->n[0], a->n[1]);
}

void applyRotateAxisAngle(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixRotateAxisAngle(m, a->n[0], a->n[1], a->n[2], a->n[3]);
}

void applySkewX(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixSkewX(m, a->n[0]);
}

void applySkewY(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixSkewY(m, a->n[0]);
}

void applyMultiply(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixMultiply(m, &a->matrix);
}

void applyPreMultiply(PrDomMatrix* m, const Arguments* a) {
    prDomMatrixPreMultiply(m, &a->matrix);
}

void applyFlipX(PrDomMatrix* m, const Arguments* a) {
    (void)a;
    prDomMatrixScale(m, -1, 1, 1, 0, 0, 0);
}

void applyFlipY(PrDomMatrix* m, const Arguments* a) {
    (void)a;
    prDomMatrixScale(m, 1, -1, 1, 0, 0, 0);
}

void applyInvert(PrDomMatrix* m, const Arguments* a) {
    (void)a;
    prDomMatrixInvert(m);
}

// geometry-1/#dommatrixreadonly and #dommatrix, by OperationKind. Each read-only method applies its Self counterpart to
// a copy.
constexpr Operation kOperations[] = {
    {readDefaults<3>, applyTranslate},
    {readScale, applyScale},
    {readDefaults<4, 1>, applyScale3d},
    {readDefaults<2, 1, 1>, applyScaleNonUniform},
    {readRotate, applyRotate},
    {readDefaults<2>, applyRotateFromVector},
    {readDefaults<4>, applyRotateAxisAngle},
    {readDefaults<1>, applySkewX},
    {readDefaults<1>, applySkewY},
    {readOther, applyMultiply},
    {readOther, applyPreMultiply},
    {readNothing, applyFlipX},
    {readNothing, applyFlipY},
    {readNothing, applyInvert},
};

// A read-only method, which returns a new DOMMatrix with operation `Kind` applied to a copy.
template <OperationKind Kind>
bool applyToCopy(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Arguments arguments = {};
    PrDomMatrix* matrix = matrixThis(call, &kMatrixReadOnlyClass);
    if (matrix == nullptr || !kOperations[Kind].read(call, &arguments))
        return false;
    PrDomMatrix copy = *matrix;
    kOperations[Kind].apply(&copy, &arguments);
    return resultObject(call, wrapValue(prJsCallRealm(call), &kMatrixClass, copy));
}

// A DOMMatrix Self method, which applies operation `Kind` in place and returns the matrix.
template <OperationKind Kind>
bool applyToSelf(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Arguments arguments = {};
    PrDomMatrix* matrix = matrixThis(call, &kMatrixClass);
    if (matrix == nullptr || !kOperations[Kind].read(call, &arguments))
        return false;
    kOperations[Kind].apply(matrix, &arguments);
    return commit(call, &kMatrixReflectingClass) && prJsCallReturn(call, prJsCallThis(call));
}

// The numbers of a sequence argument, of which a matrix takes 6 or 16.
struct Numbers {
    PrJsRealm* realm;
    double values[16];
    uint32_t count;
};

bool readNumber(void* PR_NULLABLE context, PrJsValue value) {
    Numbers* numbers = static_cast<Numbers*>(context);
    double number = 0;
    if (!prJsValueToNumber(numbers->realm, value, &number))
        return false;
    if (numbers->count < countOf(numbers->values))
        numbers->values[numbers->count] = number;
    ++numbers->count;
    return true;
}

// The matrix that DOMMatrix's constructor's argument describes, a sequence of numbers or a string that CSS's transform
// syntax parses (geometry-1/#dom-dommatrix-dommatrix). Throws a TypeError, or a SyntaxError for a string that does not
// parse.
bool matrixFromArgument(PrJsCall* call, const DomJsGeometry* geometry, PrJsValue init, PrDomMatrix* out) {
    PrJsRealm* realm = prJsCallRealm(call);
    *out = prDomMatrixIdentity();
    if (prJsValueIsUndefined(init))
        return true;
    // The (DOMString or sequence<unrestricted double>) union takes an object as a sequence if it is iterable, and any
    // other value as a string (webidl/#js-union).
    PrJsValue method = prJsUndefined();
    if (prJsValueObject(init) != nullptr && !prJsValueMethod(realm, init, PrJsWellKnownSymbol_Iterator, &method))
        return false;
    if (prJsValueIsUndefined(method)) {
        PrStringView text = {};
        if (!prJsValueToString(realm, init, &text))
            return false;
        if (geometry->parse == nullptr)
            return typeError(call, "a string describes no matrix where no CSS parses it");
        return geometry->parse(text, out) == PrStatus_Ok || prWebIdlJsThrow(realm, "SyntaxError", "");
    }
    Numbers numbers = {.realm = realm, .values = {}, .count = 0};
    if (!prJsValueIterate(realm, init, method, readNumber, &numbers))
        return false;
    if (numbers.count > 16 || prDomMatrixFromValues(numbers.values, numbers.count, out) != PrStatus_Ok)
        return typeError(call, "a matrix takes 6 or 16 values");
    return true;
}

// geometry-1/#dom-dommatrixreadonly-dommatrixreadonly, of `HostClass`.
template <const PrJsHostClass* HostClass>
bool matrixConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomMatrix matrix;
    const DomJsGeometry* geometry = static_cast<const DomJsGeometry*>(context);
    if (!constructing(call) || !matrixFromArgument(call, geometry, prJsCallArg(call, 0), &matrix))
        return false;
    return resultObject(call, wrapValue(prJsCallRealm(call), HostClass, matrix));
}

// geometry-1/#dom-dommatrixreadonly-frommatrix, of `HostClass`.
template <const PrJsHostClass* HostClass>
bool matrixFromMatrix(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomMatrix matrix;
    if (!matrixFromInit(prJsCallRealm(call), prJsCallArg(call, 0), &matrix))
        return false;
    return resultObject(call, wrapValue(prJsCallRealm(call), HostClass, matrix));
}

// geometry-1/#dom-dommatrixreadonly-fromfloat32array and fromFloat64Array, of `HostClass`, by `Float64`.
template <const PrJsHostClass* HostClass, bool Float64>
bool matrixFromFloatArray(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsValue array = prJsCallArg(call, 0);
    PrJsTypedArrayType type;
    PrJsTypedArrayType wanted = Float64 ? PrJsTypedArrayType_Float64 : PrJsTypedArrayType_Float32;
    if (!prJsTypedArrayType(array, &type) || type != wanted)
        return typeError(call, Float64 ? "the value is not a Float64Array" : "the value is not a Float32Array");
    PrByteView bytes = {};
    if (!prJsValueBytes(array, false, &bytes))
        return typeError(call, "the array's buffer is shared");
    size_t size = Float64 ? sizeof(double) : sizeof(float);
    double values[16];
    size_t count = bytes.size / size;
    for (size_t i = 0; i < count && i < 16; ++i) {
        if (Float64) {
            prMemCopy(&values[i], bytes.data + i * size, size);
        } else {
            float value = 0;
            prMemCopy(&value, bytes.data + i * size, size);
            values[i] = double(value);
        }
    }
    PrDomMatrix matrix;
    if (count > 16 || prDomMatrixFromValues(values, uint32_t(count), &matrix) != PrStatus_Ok)
        return typeError(call, "a matrix takes 6 or 16 values");
    return resultObject(call, wrapValue(prJsCallRealm(call), HostClass, matrix));
}

// a to f and m11 to m44, by the index of their element.
template <uint32_t Index>
bool elementGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomMatrix* matrix = matrixThis(call, &kMatrixReadOnlyClass);
    return matrix != nullptr && prJsCallReturn(call, prJsNumber(matrix->m[Index]));
}

template <uint32_t Index>
bool elementSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomMatrix* matrix = matrixThis(call, &kMatrixClass);
    double value = 0;
    if (matrix == nullptr || !prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    prDomMatrixSetElement(matrix, Index, value);
    return commit(call, &kMatrixReflectingClass);
}

bool matrixIs2D(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomMatrix* matrix = matrixThis(call, &kMatrixReadOnlyClass);
    return matrix != nullptr && prJsCallReturn(call, prJsBool(matrix->is2D));
}

bool matrixIsIdentity(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomMatrix* matrix = matrixThis(call, &kMatrixReadOnlyClass);
    return matrix != nullptr && prJsCallReturn(call, prJsBool(prDomMatrixIsIdentity(matrix)));
}

// toFloat32Array and toFloat64Array, by `Float64`.
template <bool Float64>
bool matrixToFloatArray(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomMatrix* matrix = matrixThis(call, &kMatrixReadOnlyClass);
    if (matrix == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    if (Float64) {
        PrByteView bytes = {reinterpret_cast<const uint8_t*>(matrix->m), sizeof(matrix->m)};
        return resultObject(call, prJsObjectCreateTypedArray(realm, PrJsTypedArrayType_Float64, bytes));
    }
    float values[16];
    for (uint32_t i = 0; i < 16; ++i)
        values[i] = float(matrix->m[i]);
    PrByteView bytes = {reinterpret_cast<const uint8_t*>(values), sizeof(values)};
    return resultObject(call, prJsObjectCreateTypedArray(realm, PrJsTypedArrayType_Float32, bytes));
}

// The attributes, in the order in which the interface declares them.
constexpr MatrixElement kAttributes[] = {
    {"a", 0}, {"b", 1}, {"c", 4}, {"d", 5}, {"e", 12}, {"f", 13}, {"m11", 0}, {"m12", 1}, {"m13", 2}, {"m14", 3},
    {"m21", 4}, {"m22", 5}, {"m23", 6}, {"m24", 7}, {"m31", 8}, {"m32", 9}, {"m33", 10}, {"m34", 11}, {"m41", 12},
    {"m42", 13}, {"m43", 14}, {"m44", 15},
};

// webidl/#default-tojson-steps
bool matrixToJson(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomMatrix* matrix = matrixThis(call, &kMatrixReadOnlyClass);
    if (matrix == nullptr)
        return false;
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* object = newObject(realm);
    for (const MatrixElement& attribute : kAttributes)
        setNumber(realm, object, attribute.name, matrix->m[attribute.index]);
    prJsObjectDefine(heap, object, "is2D", prJsBool(matrix->is2D), PrJsAttribute_All);
    prJsObjectDefine(heap, object, "isIdentity", prJsBool(prDomMatrixIsIdentity(matrix)), PrJsAttribute_All);
    return resultObject(call, object);
}

// geometry-1/#dom-dommatrixreadonly-transformpoint
bool matrixTransformPoint(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomMatrix* matrix = matrixThis(call, &kMatrixReadOnlyClass);
    PrDomPoint point;
    if (matrix == nullptr || !pointFromInit(realm, prJsCallArg(call, 0), &point))
        return false;
    return resultObject(call, wrapValue(realm, &kPointClass, prDomPointMatrixTransform(&point, matrix)));
}

// geometry-1/#dom-dompointreadonly-matrixtransform
bool pointMatrixTransform(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomPoint* point = pointThis(call, &kPointReadOnlyClass);
    PrDomMatrix matrix;
    if (point == nullptr || !matrixFromInit(realm, prJsCallArg(call, 0), &matrix))
        return false;
    return resultObject(call, wrapValue(realm, &kPointClass, prDomPointMatrixTransform(point, &matrix)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Rectangles (geometry-1/#DOMRect)

PrDomRect* PR_NULLABLE rectThis(PrJsCall* call, const PrJsHostClass* hostClass) {
    return geometryThis(call, hostClass, &kRectReflectingClass, rectPart);
}

// geometry-1/#dictdef-domrectinit, with its members read in lexicographic order.
bool rectFromInit(PrJsRealm* realm, PrJsValue value, PrDomRect* out) {
    *out = {};
    bool present = false;
    return dictionary(realm, value, &present) && (!present || (memberNumber(realm, value, "height", &out->height) &&
        memberNumber(realm, value, "width", &out->width) && memberNumber(realm, value, "x", &out->x) &&
        memberNumber(realm, value, "y", &out->y)));
}

// geometry-1/#dom-domrectreadonly-domrectreadonly, of `HostClass`.
template <const PrJsHostClass* HostClass>
bool rectConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomRect rect;
    if (!constructing(call) || !argNumber(call, 0, 0, &rect.x) || !argNumber(call, 1, 0, &rect.y) ||
            !argNumber(call, 2, 0, &rect.width) || !argNumber(call, 3, 0, &rect.height))
        return false;
    return resultObject(call, wrapValue(prJsCallRealm(call), HostClass, rect));
}

// geometry-1/#dom-domrectreadonly-fromrect, of `HostClass`.
template <const PrJsHostClass* HostClass>
bool rectFromRect(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomRect rect;
    if (!rectFromInit(prJsCallRealm(call), prJsCallArg(call, 0), &rect))
        return false;
    return resultObject(call, wrapValue(prJsCallRealm(call), HostClass, rect));
}

template <double PrDomRect::*Field>
bool rectField(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomRect* rect = rectThis(call, &kRectReadOnlyClass);
    return rect != nullptr && prJsCallReturn(call, prJsNumber(rect->*Field));
}

template <double (*Fn)(const PrDomRect*)>
bool rectEdge(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomRect* rect = rectThis(call, &kRectReadOnlyClass);
    return rect != nullptr && prJsCallReturn(call, prJsNumber(Fn(rect)));
}

template <double PrDomRect::*Field>
bool rectSetField(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomRect* rect = rectThis(call, &kRectClass);
    double value = 0;
    if (rect == nullptr || !prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    rect->*Field = value;
    return commit(call, &kRectReflectingClass);
}

bool rectToJson(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomRect* rect = rectThis(call, &kRectReadOnlyClass);
    if (rect == nullptr)
        return false;
    PrJsObject* object = newObject(realm);
    const PrStringView names[] = {"x", "y", "width", "height", "top", "right", "bottom", "left"};
    const double values[] = {
        rect->x, rect->y, rect->width, rect->height,
        prDomRectTop(rect), prDomRectRight(rect), prDomRectBottom(rect), prDomRectLeft(rect),
    };
    for (uint32_t i = 0; i < countOf(names); ++i)
        setNumber(realm, object, names[i], values[i]);
    return resultObject(call, object);
}

// ---------------------------------------------------------------------------------------------------------------------
// Quadrilaterals (geometry-1/#DOMQuad), whose corners are DOMPoints that the quadrilateral keeps for script

constexpr PrStringView kCorners[] = {"p1", "p2", "p3", "p4"};

// Returns a new DOMQuad whose corners are new DOMPoints at the corners of `quad`.
PrJsObject* newQuad(PrJsRealm* realm, const PrDomQuad& quad) {
    PrJsValue points[4];
    for (uint32_t i = 0; i < 4; ++i)
        points[i] = prJsObjectValue(wrapValue(realm, &kPointClass, quad.p[i]));
    return wrapHeld(realm, &kQuadClass, points, 4);
}

Held* PR_NULLABLE quadThis(PrJsCall* call) {
    return static_cast<Held*>(prJsCallThisHandle(call, &kQuadClass));
}

// geometry-1/#dom-domquad-domquad
bool quadConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomQuad quad;
    if (!constructing(call))
        return false;
    for (uint32_t i = 0; i < 4; ++i) {
        if (!pointFromInit(prJsCallRealm(call), prJsCallArg(call, i), &quad.p[i]))
            return false;
    }
    return resultObject(call, newQuad(prJsCallRealm(call), quad));
}

// geometry-1/#dom-domquad-fromrect
bool quadFromRect(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomRect rect;
    if (!rectFromInit(prJsCallRealm(call), prJsCallArg(call, 0), &rect))
        return false;
    return resultObject(call, newQuad(prJsCallRealm(call), prDomQuadFromRect(&rect)));
}

// geometry-1/#dom-domquad-fromquad. Its DOMQuadInit (geometry-1/#dictdef-domquadinit) is read in lexicographic order.
bool quadFromQuad(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue init = prJsCallArg(call, 0);
    bool present = false;
    if (!dictionary(realm, init, &present))
        return false;
    PrDomQuad quad;
    for (uint32_t i = 0; i < 4; ++i) {
        PrJsValue member = prJsUndefined();
        if ((present && !prJsValueProperty(realm, init, kCorners[i], &member)) ||
                !pointFromInit(realm, member, &quad.p[i]))
            return false;
    }
    return resultObject(call, newQuad(realm, quad));
}

template <uint32_t Index>
bool quadCorner(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Held* corners = quadThis(call);
    return corners != nullptr && prJsCallReturn(call, corners->items[Index].value);
}

// geometry-1/#dom-domquad-getbounds, of the corners as they are now.
bool quadGetBounds(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Held* corners = quadThis(call);
    if (corners == nullptr)
        return false;
    PrDomQuad quad;
    for (uint32_t i = 0; i < 4; ++i)
        quad.p[i] = *static_cast<PrDomPoint*>(prJsValueHandle(corners->items[i].value, &kPointReadOnlyClass));
    return resultObject(call, wrapValue(prJsCallRealm(call), &kRectClass, prDomQuadGetBounds(&quad)));
}

bool quadToJson(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    Held* corners = quadThis(call);
    if (corners == nullptr)
        return false;
    PrJsObject* object = newObject(realm);
    for (uint32_t i = 0; i < 4; ++i)
        prJsObjectDefine(prJsRealmHeap(realm), object, kCorners[i], corners->items[i].value, PrJsAttribute_All);
    return resultObject(call, object);
}

// ---------------------------------------------------------------------------------------------------------------------
// DOMRectList (geometry-1/#DOMRectList)

Held* PR_NULLABLE listThis(PrJsCall* call) {
    return static_cast<Held*>(prJsCallThisHandle(call, &kRectListClass));
}

bool rectListLength(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Held* list = listThis(call);
    return list != nullptr && prJsCallReturn(call, prJsNumber(list->count));
}

bool rectListItem(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    Held* list = listThis(call);
    uint32_t index = 0;
    if (list == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &index))
        return false;
    return prJsCallReturn(call, index < list->count ? list->items[index].value : prJsNull());
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

constexpr PrJsMember kPointReadOnlyMembers[] = {
    jsStaticOperation("fromPoint", 0, pointFromPoint<&kPointReadOnlyClass>),
    jsAttribute("x", pointGet<0>),
    jsAttribute("y", pointGet<1>),
    jsAttribute("z", pointGet<2>),
    jsAttribute("w", pointGet<3>),
    jsOperation("matrixTransform", 0, pointMatrixTransform),
    jsOperation("toJSON", 0, pointToJson),
};

constexpr PrJsMember kPointMembers[] = {
    jsStaticOperation("fromPoint", 0, pointFromPoint<&kPointClass>),
    jsAttribute("x", pointGet<0>, pointSet<0>),
    jsAttribute("y", pointGet<1>, pointSet<1>),
    jsAttribute("z", pointGet<2>, pointSet<2>),
    jsAttribute("w", pointGet<3>, pointSet<3>),
};

constexpr PrJsMember kRectReadOnlyMembers[] = {
    jsStaticOperation("fromRect", 0, rectFromRect<&kRectReadOnlyClass>),
    jsAttribute("x", rectField<&PrDomRect::x>),
    jsAttribute("y", rectField<&PrDomRect::y>),
    jsAttribute("width", rectField<&PrDomRect::width>),
    jsAttribute("height", rectField<&PrDomRect::height>),
    jsAttribute("top", rectEdge<prDomRectTop>),
    jsAttribute("right", rectEdge<prDomRectRight>),
    jsAttribute("bottom", rectEdge<prDomRectBottom>),
    jsAttribute("left", rectEdge<prDomRectLeft>),
    jsOperation("toJSON", 0, rectToJson),
};

constexpr PrJsMember kRectMembers[] = {
    jsStaticOperation("fromRect", 0, rectFromRect<&kRectClass>),
    jsAttribute("x", rectField<&PrDomRect::x>, rectSetField<&PrDomRect::x>),
    jsAttribute("y", rectField<&PrDomRect::y>, rectSetField<&PrDomRect::y>),
    jsAttribute("width", rectField<&PrDomRect::width>, rectSetField<&PrDomRect::width>),
    jsAttribute("height", rectField<&PrDomRect::height>, rectSetField<&PrDomRect::height>),
};

constexpr PrJsMember kQuadMembers[] = {
    jsStaticOperation("fromRect", 0, quadFromRect),
    jsStaticOperation("fromQuad", 0, quadFromQuad),
    jsAttribute("p1", quadCorner<0>),
    jsAttribute("p2", quadCorner<1>),
    jsAttribute("p3", quadCorner<2>),
    jsAttribute("p4", quadCorner<3>),
    jsOperation("getBounds", 0, quadGetBounds),
    jsOperation("toJSON", 0, quadToJson),
};

constexpr PrJsMember kRectListMembers[] = {jsAttribute("length", rectListLength), jsOperation("item", 1, rectListItem)};

constexpr PrJsMember kMatrixReadOnlyMembers[] = {
    jsStaticOperation("fromMatrix", 0, matrixFromMatrix<&kMatrixReadOnlyClass>),
    jsStaticOperation("fromFloat32Array", 1, matrixFromFloatArray<&kMatrixReadOnlyClass, false>),
    jsStaticOperation("fromFloat64Array", 1, matrixFromFloatArray<&kMatrixReadOnlyClass, true>),
    jsAttribute("a", elementGet<0>),
    jsAttribute("b", elementGet<1>),
    jsAttribute("c", elementGet<4>),
    jsAttribute("d", elementGet<5>),
    jsAttribute("e", elementGet<12>),
    jsAttribute("f", elementGet<13>),
    jsAttribute("m11", elementGet<0>),
    jsAttribute("m12", elementGet<1>),
    jsAttribute("m13", elementGet<2>),
    jsAttribute("m14", elementGet<3>),
    jsAttribute("m21", elementGet<4>),
    jsAttribute("m22", elementGet<5>),
    jsAttribute("m23", elementGet<6>),
    jsAttribute("m24", elementGet<7>),
    jsAttribute("m31", elementGet<8>),
    jsAttribute("m32", elementGet<9>),
    jsAttribute("m33", elementGet<10>),
    jsAttribute("m34", elementGet<11>),
    jsAttribute("m41", elementGet<12>),
    jsAttribute("m42", elementGet<13>),
    jsAttribute("m43", elementGet<14>),
    jsAttribute("m44", elementGet<15>),
    jsAttribute("is2D", matrixIs2D),
    jsAttribute("isIdentity", matrixIsIdentity),
    jsOperation("translate", 0, applyToCopy<OperationKind_Translate>),
    jsOperation("scale", 0, applyToCopy<OperationKind_Scale>),
    jsOperation("scaleNonUniform", 0, applyToCopy<OperationKind_ScaleNonUniform>),
    jsOperation("scale3d", 0, applyToCopy<OperationKind_Scale3d>),
    jsOperation("rotate", 0, applyToCopy<OperationKind_Rotate>),
    jsOperation("rotateFromVector", 0, applyToCopy<OperationKind_RotateFromVector>),
    jsOperation("rotateAxisAngle", 0, applyToCopy<OperationKind_RotateAxisAngle>),
    jsOperation("skewX", 0, applyToCopy<OperationKind_SkewX>),
    jsOperation("skewY", 0, applyToCopy<OperationKind_SkewY>),
    jsOperation("multiply", 0, applyToCopy<OperationKind_Multiply>),
    jsOperation("flipX", 0, applyToCopy<OperationKind_FlipX>),
    jsOperation("flipY", 0, applyToCopy<OperationKind_FlipY>),
    jsOperation("inverse", 0, applyToCopy<OperationKind_Invert>),
    jsOperation("transformPoint", 0, matrixTransformPoint),
    jsOperation("toFloat32Array", 0, matrixToFloatArray<false>),
    jsOperation("toFloat64Array", 0, matrixToFloatArray<true>),
    jsOperation("toJSON", 0, matrixToJson),
};

constexpr PrJsMember kMatrixMembers[] = {
    jsStaticOperation("fromMatrix", 0, matrixFromMatrix<&kMatrixClass>),
    jsStaticOperation("fromFloat32Array", 1, matrixFromFloatArray<&kMatrixClass, false>),
    jsStaticOperation("fromFloat64Array", 1, matrixFromFloatArray<&kMatrixClass, true>),
    jsAttribute("a", elementGet<0>, elementSet<0>),
    jsAttribute("b", elementGet<1>, elementSet<1>),
    jsAttribute("c", elementGet<4>, elementSet<4>),
    jsAttribute("d", elementGet<5>, elementSet<5>),
    jsAttribute("e", elementGet<12>, elementSet<12>),
    jsAttribute("f", elementGet<13>, elementSet<13>),
    jsAttribute("m11", elementGet<0>, elementSet<0>),
    jsAttribute("m12", elementGet<1>, elementSet<1>),
    jsAttribute("m13", elementGet<2>, elementSet<2>),
    jsAttribute("m14", elementGet<3>, elementSet<3>),
    jsAttribute("m21", elementGet<4>, elementSet<4>),
    jsAttribute("m22", elementGet<5>, elementSet<5>),
    jsAttribute("m23", elementGet<6>, elementSet<6>),
    jsAttribute("m24", elementGet<7>, elementSet<7>),
    jsAttribute("m31", elementGet<8>, elementSet<8>),
    jsAttribute("m32", elementGet<9>, elementSet<9>),
    jsAttribute("m33", elementGet<10>, elementSet<10>),
    jsAttribute("m34", elementGet<11>, elementSet<11>),
    jsAttribute("m41", elementGet<12>, elementSet<12>),
    jsAttribute("m42", elementGet<13>, elementSet<13>),
    jsAttribute("m43", elementGet<14>, elementSet<14>),
    jsAttribute("m44", elementGet<15>, elementSet<15>),
    jsOperation("multiplySelf", 0, applyToSelf<OperationKind_Multiply>),
    jsOperation("preMultiplySelf", 0, applyToSelf<OperationKind_PreMultiply>),
    jsOperation("translateSelf", 0, applyToSelf<OperationKind_Translate>),
    jsOperation("scaleSelf", 0, applyToSelf<OperationKind_Scale>),
    jsOperation("scale3dSelf", 0, applyToSelf<OperationKind_Scale3d>),
    jsOperation("rotateSelf", 0, applyToSelf<OperationKind_Rotate>),
    jsOperation("rotateFromVectorSelf", 0, applyToSelf<OperationKind_RotateFromVector>),
    jsOperation("rotateAxisAngleSelf", 0, applyToSelf<OperationKind_RotateAxisAngle>),
    jsOperation("skewXSelf", 0, applyToSelf<OperationKind_SkewX>),
    jsOperation("skewYSelf", 0, applyToSelf<OperationKind_SkewY>),
    jsOperation("invertSelf", 0, applyToSelf<OperationKind_Invert>),
};

template <size_t Count>
constexpr PrJsClassDesc classDesc(const PrJsHostClass* hostClass, PrStringView parent,
        PrJsNativeFn PR_NULLABLE constructor, const PrJsMember (&members)[Count], PrJsClassFlags flags = 0) {
    return {
        .name = hostClass->name,
        .parent = parent,
        .hostClass = hostClass,
        .constructor = constructor,
        .members = members,
        .memberCount = uint32_t(Count),
        .flags = flags,
    };
}

constexpr PrJsClassDesc kInterfaces[] = {
    classDesc(&kPointReadOnlyClass, {}, pointConstruct<&kPointReadOnlyClass>, kPointReadOnlyMembers),
    classDesc(&kPointClass, "DOMPointReadOnly", pointConstruct<&kPointClass>, kPointMembers),
    classDesc(&kRectReadOnlyClass, {}, rectConstruct<&kRectReadOnlyClass>, kRectReadOnlyMembers),
    classDesc(&kRectClass, "DOMRectReadOnly", rectConstruct<&kRectClass>, kRectMembers),
    classDesc(&kQuadClass, {}, quadConstruct, kQuadMembers),
    classDesc(&kRectListClass, {}, nullptr, kRectListMembers, PrJsClassFlag_Iterable),
    classDesc(&kMatrixReadOnlyClass, {}, matrixConstruct<&kMatrixReadOnlyClass>, kMatrixReadOnlyMembers),
    classDesc(&kMatrixClass, "DOMMatrixReadOnly", matrixConstruct<&kMatrixClass>, kMatrixMembers),
};

// The interfaces that [LegacyWindowAlias] gives other names on the global object (geometry-1/#dompoint, #domrect and
// #dommatrix).
struct WindowAlias {
    PrStringView interface;
    PrStringView alias;
};

constexpr WindowAlias kAliases[] = {
    {"DOMPoint", "SVGPoint"},
    {"DOMRect", "SVGRect"},
    {"DOMMatrix", "SVGMatrix"},
    {"DOMMatrix", "WebKitCSSMatrix"},
};

} // namespace

void domJsDefineGeometry(PrJsRealm* realm, DomJsGeometry* geometry) {
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(realm, &interface, geometry);
    prJsRealmSetPrototype(realm, &kPointReflectingClass, prJsRealmClassPrototype(realm, "DOMPoint"));
    prJsRealmSetPrototype(realm, &kRectReflectingClass, prJsRealmClassPrototype(realm, "DOMRect"));
    prJsRealmSetPrototype(realm, &kMatrixReflectingClass, prJsRealmClassPrototype(realm, "DOMMatrix"));
    PrJsHeap* heap = prJsRealmHeap(realm);
    for (const WindowAlias& alias : kAliases) {
        PrJsObject* constructor = prJsRealmClassConstructor(realm, alias.interface);
        prJsObjectDefine(heap, prJsRealmGlobal(realm), alias.alias, prJsObjectValue(constructor),
            PrJsAttribute_Writable | PrJsAttribute_Configurable);
    }
}

PrJsObject* domJsRect(PrJsRealm* realm, PrDomRect rect) {
    return wrapValue(realm, &kRectClass, rect);
}

PrJsObject* domJsRectReadOnly(PrJsRealm* realm, PrDomRect rect) {
    return wrapValue(realm, &kRectReadOnlyClass, rect);
}

PrJsObject* domJsRectList(PrJsRealm* realm, const PrDomRect* PR_NULLABLE rects, uint32_t count) {
    RawArray<PrJsValue> items{};
    for (uint32_t i = 0; i < count; ++i)
        items.push(prJsObjectValue(wrapValue(realm, &kRectClass, rects[i])));
    PrJsObject* list = wrapHeld(realm, &kRectListClass, items.data, count);
    items.reset();
    return list;
}

PrJsObject* domJsMatrix(PrJsRealm* realm, PrDomMatrix matrix) {
    return wrapValue(realm, &kMatrixClass, matrix);
}

PrJsObject* domJsPoint(PrJsRealm* realm, PrDomPoint point) {
    return wrapValue(realm, &kPointClass, point);
}

PrDomMatrix* PR_NULLABLE domJsMatrixFromValue(PrJsValue value, bool mutableOnly) {
    if (void* reflected = prJsValueHandle(value, &kMatrixReflectingClass)) {
        PrDomReflected* matrix = static_cast<PrDomReflected*>(reflected);
        matrix->reflection->read(matrix);
        return &matrix->value.matrix;
    }
    return static_cast<PrDomMatrix*>(prJsValueHandle(value, mutableOnly ? &kMatrixClass : &kMatrixReadOnlyClass));
}

bool domJsPointFromValue(PrJsValue value, PrDomPoint* out) {
    if (void* handle = prJsValueHandle(value, &kPointReflectingClass)) {
        PrDomReflected* reflected = static_cast<PrDomReflected*>(handle);
        reflected->reflection->read(reflected);
        *out = reflected->value.point;
        return true;
    }
    PrDomPoint* point = static_cast<PrDomPoint*>(prJsValueHandle(value, &kPointReadOnlyClass));
    if (point != nullptr)
        *out = *point;
    return point != nullptr;
}

bool domJsRectFromValue(PrJsValue value, PrDomRect* out) {
    if (void* handle = prJsValueHandle(value, &kRectReflectingClass)) {
        PrDomReflected* reflected = static_cast<PrDomReflected*>(handle);
        reflected->reflection->read(reflected);
        *out = reflected->value.rect;
        return true;
    }
    PrDomRect* rect = static_cast<PrDomRect*>(prJsValueHandle(value, &kRectReadOnlyClass));
    if (rect != nullptr)
        *out = *rect;
    return rect != nullptr;
}

PrJsObject* domJsPointReflecting(PrJsRealm* realm, PrDomReflected* reflected) {
    return prJsWrap(realm, &kPointReflectingClass, reflected);
}

PrJsObject* domJsRectReflecting(PrJsRealm* realm, PrDomReflected* reflected) {
    return prJsWrap(realm, &kRectReflectingClass, reflected);
}

PrJsObject* domJsMatrixReflecting(PrJsRealm* realm, PrDomReflected* reflected) {
    return prJsWrap(realm, &kMatrixReflectingClass, reflected);
}

PrDomReflected* PR_NULLABLE domJsReflectedFromValue(PrJsValue value) {
    const PrJsHostClass* classes[] = {&kPointReflectingClass, &kRectReflectingClass, &kMatrixReflectingClass};
    for (const PrJsHostClass* hostClass : classes) {
        if (void* handle = prJsValueHandle(value, hostClass))
            return static_cast<PrDomReflected*>(handle);
    }
    return nullptr;
}

bool domJsMatrixCommit(PrJsRealm* realm, PrJsValue value) {
    void* handle = prJsValueHandle(value, &kMatrixReflectingClass);
    if (handle == nullptr)
        return true;
    PrDomReflected* reflected = static_cast<PrDomReflected*>(handle);
    if (reflected->reflection->write(reflected) == PrStatus_Ok)
        return true;
    reflected->reflection->read(reflected);
    return prWebIdlJsThrow(realm, "NoModificationAllowedError", "");
}

bool domJsPointInitRead(PrJsRealm* realm, PrJsValue value, PrDomPoint* out) {
    return pointFromInit(realm, value, out);
}

bool domJsMatrix2DInitRead(PrJsRealm* realm, PrJsValue value, PrDomMatrix* out) {
    *out = prDomMatrixIdentity();
    bool present = false;
    return dictionary(realm, value, &present) && (!present || matrix2DFromInit(realm, value, out));
}

// geometry-1/#create-a-dommatrix-from-the-2d-dictionary: the identity matrix but for the 2D elements that it gives.
} // namespace pr_impl

PR_ASSUME_NONNULL_END
