// Evaluating a Lottie animation's expressions with lib/js.
//
// lottie-spec - https://lottie.github.io/lottie-spec/
//
// Each expression compiles once into a function of a scope object. The prelude (lottie_expression_prelude.h) fills the
// scope with After Effects' names. The native functions it calls access the animation's tree of nodes.

#include "lottie/src/lottie_expression.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/clock.h"
#include "pr/js.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"

#include "lottie/src/lottie_eval.h"
#include "lottie/src/lottie_expression_prelude.h"

namespace pr_impl {

// An animation's expression evaluator, and the expressions it has compiled.
struct LottieExpressions {
    PrClock* clock;                     // stands at the Unix epoch, so that dates are the same on every frame
    PrJsHeap* heap;
    PrJsRealm* realm;
    PrJsRoot* PR_NULLABLE compile;      // converts an expression's source to its function
    PrJsRoot* PR_NULLABLE evaluate;     // the evaluator that the prelude returns, or null if it threw
    const LottieAnimation* animation;

    // The compiled functions, in compilation order, with null for an expression that did not compile. For each
    // property, the index of its function, or kLottieNone if it is not compiled yet.
    RawArray<PrJsRoot*> functions;
    RawArray<uint32_t> functionOf;

    // A cache of each property's value, because an expression is evaluated once per frame however often it is read. For
    // each property: the frame at which it was last evaluated, the index of its value in `values` or kLottieNone if
    // there is none yet, and whether the expression returned a value.
    RawArray<double> frameOf;
    RawArray<uint32_t> valueOf;
    RawArray<uint8_t> answered;
    RawArray<float> values;
};

namespace {

// The maximum number of floats in a value converted into JavaScript.
constexpr uint32_t kExpressionMaxFloats = 1u << 20;

// The accessor name for each role. Groups that only the interfaces use are named with "$".
struct RoleName {
    const char* accessor;
    LottieRole role;
};

constexpr RoleName kRoleNames[] = {
    {"transform", LottieRole_Transform},       {"$contents", LottieRole_Contents},
    {"$effects", LottieRole_Effects},          {"$masks", LottieRole_Masks},
    {"$effect", LottieRole_Effect},            {"$mask", LottieRole_Mask},
    {"$shapeGroup", LottieRole_ShapeGroup},    {"anchorPoint", LottieRole_AnchorPoint},
    {"position", LottieRole_Position},         {"xPosition", LottieRole_PositionX},
    {"yPosition", LottieRole_PositionY},       {"zPosition", LottieRole_PositionZ},
    {"scale", LottieRole_Scale},               {"rotation", LottieRole_Rotation},
    {"xRotation", LottieRole_RotationX},       {"yRotation", LottieRole_RotationY},
    {"orientation", LottieRole_Orientation},   {"opacity", LottieRole_Opacity},
    {"skew", LottieRole_Skew},                 {"skewAxis", LottieRole_SkewAxis},
    {"path", LottieRole_Path},                 {"size", LottieRole_Size},
    {"roundness", LottieRole_Roundness},       {"color", LottieRole_Color},
    {"strokeWidth", LottieRole_StrokeWidth},   {"start", LottieRole_Start},
    {"end", LottieRole_End},                   {"offset", LottieRole_Offset},
    {"points", LottieRole_Points},             {"outerRadius", LottieRole_OuterRadius},
    {"innerRadius", LottieRole_InnerRadius},   {"outerRoundness", LottieRole_OuterRoundness},
    {"innerRoundness", LottieRole_InnerRoundness}, {"copies", LottieRole_Copies},
    {"amount", LottieRole_Amount},             {"maskPath", LottieRole_MaskPath},
    {"maskOpacity", LottieRole_MaskOpacity},   {"maskExpansion", LottieRole_MaskExpansion},
    {"timeRemap", LottieRole_TimeRemap},
};

const LottieAnimation& animationOf(PrJsCall* call) {
    return *static_cast<LottieExpressions*>(prJsRealmHostContext(prJsCallRealm(call)))->animation;
}

PrJsHeap* heapOf(PrJsCall* call) {
    return prJsRealmHeap(prJsCallRealm(call));
}

double numberArg(PrJsCall* call, uint32_t index) {
    double number = 0;
    prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, index), &number);
    return number;
}

// Returns the node that an argument names. Returns kLottieNone if the argument names no node, or an index past the
// animation's nodes.
uint32_t nodeArg(PrJsCall* call, uint32_t index) {
    int32_t node = -1;
    prJsValueToInt32(prJsCallRealm(call), prJsCallArg(call, index), &node);
    return node < 0 || uint32_t(node) >= animationOf(call).nodes.count ? kLottieNone : uint32_t(node);
}

PrJsValue nodeValue(uint32_t node) {
    return prJsNumber(node == kLottieNone ? -1 : double(node));
}

const LottieNode* PR_NULLABLE nodeOf(PrJsCall* call) {
    uint32_t node = nodeArg(call, 0);
    return node == kLottieNone ? nullptr : &animationOf(call).nodes.data[node];
}

const LottieLayer* PR_NULLABLE layerOf(PrJsCall* call) {
    const LottieNode* node = nodeOf(call);
    return node == nullptr || node->layer == kLottieNone ? nullptr : &animationOf(call).layers.data[node->layer];
}

double secondsOf(const LottieAnimation& a, double frames) {
    return a.info.frameRate > 0 ? frames / a.info.frameRate : 0;
}

bool isPath(LottieRole role) {
    return role == LottieRole_Path || role == LottieRole_MaskPath;
}

// Converts floats to JavaScript: a number, an array, or a path, according to the role.
PrJsValue floatsValue(PrJsRealm* realm, const float* values, uint32_t dims, LottieRole role) {
    if (dims == 1 && !isPath(role))
        return prJsNumber(double(values[0]));
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < dims; ++i)
        prJsArrayPush(array, prJsNumber(double(values[i])));
    if (!isPath(role))
        return prJsObjectValue(array);
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* path = prJsObjectCreate(heap);
    prJsObjectDefine(heap, path, "$path", prJsObjectValue(array), PrJsAttribute_All);
    return prJsObjectValue(path);
}

PrJsValue stringValue(PrJsHeap* heap, const LottieAnimation& a, LottieString s) {
    return prJsString(heap, lottieString(a, s));
}

// ---------------------------------------------------------------------------------------------------------------------
// Natives

bool nativeValue(void*, PrJsCall* call) {
    const LottieAnimation& a = animationOf(call);
    const LottieNode* node = nodeOf(call);
    if (node == nullptr || node->property == kLottieNone)
        return true;
    double seconds = numberArg(call, 1);
    bool expressed = prJsValueToBoolean(prJsCallArg(call, 2));
    uint32_t dims = lottieDims(a, node->property);
    if (dims == 0 || dims > kExpressionMaxFloats)
        return true;
    RawArray<float> values;
    values.reserve(dims);
    double frame = seconds * a.info.frameRate;
    if (expressed)
        lottieEvaluate(a, node->property, frame, values.data);
    else
        lottieEvaluateKeyframes(a, node->property, frame, values.data);
    PrJsValue value = floatsValue(prJsCallRealm(call), values.data, dims, node->role);
    values.reset();
    return prJsCallReturn(call, value);
}

bool nativeKeys(void*, PrJsCall* call) {
    const LottieNode* node = nodeOf(call);
    uint32_t count = 0;
    if (node != nullptr && node->property != kLottieNone)
        count = animationOf(call).properties.data[node->property].keyframeCount;
    return prJsCallReturn(call, prJsNumber(count));
}

bool nativeKeyTime(void*, PrJsCall* call) {
    const LottieAnimation& a = animationOf(call);
    const LottieNode* node = nodeOf(call);
    uint32_t index = 0;
    prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 1), &index);
    if (node == nullptr || node->property == kLottieNone)
        return prJsCallReturn(call, prJsNumber(0));
    const LottieProperty& p = a.properties.data[node->property];
    if (index >= p.keyframeCount)
        return prJsCallReturn(call, prJsNumber(0));
    return prJsCallReturn(call, prJsNumber(secondsOf(a, a.keyframes.data[p.keyframe + index].time)));
}

bool nativeKind(void*, PrJsCall* call) {
    const LottieNode* node = nodeOf(call);
    return prJsCallReturn(call, prJsNumber(node == nullptr ? -1 : node->kind));
}

bool nativeRole(void*, PrJsCall* call) {
    const LottieNode* node = nodeOf(call);
    return prJsCallReturn(call, prJsNumber(node == nullptr ? -1 : node->role));
}

bool nativeName(void*, PrJsCall* call) {
    const LottieNode* node = nodeOf(call);
    PrJsHeap* heap = heapOf(call);
    return prJsCallReturn(call,
        node == nullptr ? prJsString(heap, "") : stringValue(heap, animationOf(call), node->name));
}

bool nativeMatchName(void*, PrJsCall* call) {
    const LottieNode* node = nodeOf(call);
    PrJsHeap* heap = heapOf(call);
    return prJsCallReturn(call,
        node == nullptr ? prJsString(heap, "") : stringValue(heap, animationOf(call), node->matchName));
}

bool nativeIndex(void*, PrJsCall* call) {
    const LottieNode* node = nodeOf(call);
    return prJsCallReturn(call, prJsNumber(node == nullptr ? 0 : node->index));
}

bool nativeParent(void*, PrJsCall* call) {
    const LottieNode* node = nodeOf(call);
    return prJsCallReturn(call, nodeValue(node == nullptr ? kLottieNone : node->parent));
}

bool nativeChildren(void*, PrJsCall* call) {
    const LottieAnimation& a = animationOf(call);
    const LottieNode* node = nodeOf(call);
    PrJsObject* array = prJsObjectCreateArray(prJsCallRealm(call));
    for (uint32_t child = node != nullptr ? node->firstChild : kLottieNone; child != kLottieNone;
            child = a.nodes.data[child].nextSibling)
        prJsArrayPush(array, nodeValue(child));
    return prJsCallReturn(call, prJsObjectValue(array));
}

bool nativeComp(void*, PrJsCall* call) {
    const LottieAnimation& a = animationOf(call);
    const LottieNode* node = nodeOf(call);
    return prJsCallReturn(call,
        nodeValue(node == nullptr || node->comp == kLottieNone ? kLottieNone : a.comps.data[node->comp].node));
}

bool nativeCompSize(void*, PrJsCall* call) {
    const LottieAnimation& a = animationOf(call);
    const LottieNode* node = nodeOf(call);
    PrVec2 size{0, 0};
    if (node != nullptr && node->comp != kLottieNone)
        size = PrVec2{a.comps.data[node->comp].width, a.comps.data[node->comp].height};
    const float values[2] = {size.x, size.y};
    return prJsCallReturn(call, floatsValue(prJsCallRealm(call), values, 2, LottieRole_None));
}

bool nativeRoot(void*, PrJsCall* call) {
    const LottieAnimation& a = animationOf(call);
    return prJsCallReturn(call, nodeValue(a.comps.count > 0 ? a.comps.data[0].node : kLottieNone));
}

bool nativeLayerIndex(void*, PrJsCall* call) {
    const LottieLayer* layer = layerOf(call);
    return prJsCallReturn(call, prJsNumber(layer == nullptr ? 0 : layer->id));
}

bool nativeInPoint(void*, PrJsCall* call) {
    const LottieLayer* layer = layerOf(call);
    return prJsCallReturn(call, prJsNumber(layer == nullptr ? 0 : secondsOf(animationOf(call), layer->inPoint)));
}

bool nativeOutPoint(void*, PrJsCall* call) {
    const LottieLayer* layer = layerOf(call);
    return prJsCallReturn(call, prJsNumber(layer == nullptr ? 0 : secondsOf(animationOf(call), layer->outPoint)));
}

bool nativeStartTime(void*, PrJsCall* call) {
    const LottieLayer* layer = layerOf(call);
    return prJsCallReturn(call, prJsNumber(layer == nullptr ? 0 : secondsOf(animationOf(call), layer->startTime)));
}

// Returns the node of the layer's parent layer, or kLottieNone if the layer has no parent.
uint32_t parentLayerNode(const LottieAnimation& a, uint32_t node) {
    const LottieNode& n = a.nodes.data[node];
    if (n.layer == kLottieNone || n.comp == kLottieNone)
        return kLottieNone;
    uint32_t parent = a.layers.data[n.layer].parent;
    return parent == kLottieNone ? kLottieNone : a.layers.data[a.comps.data[n.comp].layers + parent].node;
}

bool nativeLayerParent(void*, PrJsCall* call) {
    uint32_t node = nodeArg(call, 0);
    return prJsCallReturn(call, nodeValue(node == kLottieNone ? node : parentLayerNode(animationOf(call), node)));
}

// Returns the layer's transform to its composition's space, including the transforms of its parents, for toComp.
bool nativeToComp(void*, PrJsCall* call) {
    const LottieAnimation& a = animationOf(call);
    double frame = numberArg(call, 1) * a.info.frameRate;
    PrMatrix4 m = prMatrix4Identity();
    uint32_t node = nodeArg(call, 0);
    for (uint32_t n = 0; node != kLottieNone && a.nodes.data[node].layer != kLottieNone && n < a.layers.count; ++n) {
        const LottieLayer& layer = a.layers.data[a.nodes.data[node].layer];
        PrMatrix4 own = lottieTransformMatrix4(a, a.transforms.data[layer.transform], frame, layer.autoOrient);
        m = prMatrix4Concat(&m, &own);
        node = parentLayerNode(a, node);
    }
    PrAffine2 t = prAffine2Identity();
    prAffine2FromMatrix4(&m, &t);
    const float values[6] = {t.a, t.b, t.c, t.d, t.e, t.f};
    return prJsCallReturn(call, floatsValue(prJsCallRealm(call), values, 6, LottieRole_None));
}

bool nativeFrameRate(void*, PrJsCall* call) {
    return prJsCallReturn(call, prJsNumber(animationOf(call).info.frameRate));
}

bool nativeRoles(void*, PrJsCall* call) {
    PrJsHeap* heap = heapOf(call);
    PrJsObject* roles = prJsObjectCreate(heap);
    for (const RoleName& r : kRoleNames)
        prJsObjectDefine(heap, roles, r.accessor, prJsNumber(r.role), PrJsAttribute_All);
    return prJsCallReturn(call, prJsObjectValue(roles));
}

struct Native {
    const char* name;
    PrJsNativeFn function;
    uint32_t length;
};

constexpr Native kNatives[] = {
    {"value", nativeValue, 3},         {"keys", nativeKeys, 1},           {"keyTime", nativeKeyTime, 2},
    {"kind", nativeKind, 1},           {"role", nativeRole, 1},           {"name", nativeName, 1},
    {"matchName", nativeMatchName, 1}, {"index", nativeIndex, 1},         {"parent", nativeParent, 1},
    {"children", nativeChildren, 1},   {"comp", nativeComp, 1},           {"compSize", nativeCompSize, 1},
    {"root", nativeRoot, 0},           {"layerIndex", nativeLayerIndex, 1}, {"inPoint", nativeInPoint, 1},
    {"outPoint", nativeOutPoint, 1},   {"startTime", nativeStartTime, 1}, {"layerParent", nativeLayerParent, 1},
    {"toComp", nativeToComp, 2},       {"frameRate", nativeFrameRate, 0}, {"roles", nativeRoles, 0},
};

// The wrapper for an expression's function. It runs the source with the scope's names available, and returns the value
// assigned to $bm_rt, the variable through which bodymovin exports the result.
constexpr const char* kCompile = "(function (source) { return new Function('$scope', 'with ($scope) {\\n' + source + '\\n}\\n'"
    " + 'return typeof $bm_rt === \"undefined\" ? undefined : $bm_rt;');})";

// Runs a script of the evaluator's realm, and writes its completion value, or drops what it threw.
bool run(LottieExpressions& e, const char* source, PrJsValue* out) {
    if (prJsEvaluate(e.realm, source, "<lottie>", 1, out))
        return true;
    prJsExceptionTake(e.heap);
    return false;
}

LottieExpressions* create(const LottieAnimation& a) {
    LottieExpressions* e = allocZeroed<LottieExpressions>();
    e->animation = &a;
    e->functionOf.reserve(a.properties.count);
    e->frameOf.reserve(a.properties.count);
    e->valueOf.reserve(a.properties.count);
    e->answered.reserve(a.properties.count);
    for (uint32_t i = 0; i < a.properties.count; ++i) {
        e->functionOf.push(kLottieNone);
        e->frameOf.push(0);
        e->valueOf.push(kLottieNone);
        e->answered.push(0);
    }
    // Expressions get only the language's built-in objects. With no host APIs, an expression gives the same value for
    // the same frame, and dates read a clock that never moves.
    e->clock = prClockManualCreate(0, PrTimeSystem{kPrTimeSystemUnixEpoch});
    e->heap = prJsHeapCreate(e->clock);
    const PrJsRealmDesc desc = {.hostContext = e};
    e->realm = prJsRealmCreate(e->heap, &desc);
    uint32_t scope = prJsScopeBegin(e->heap);
    PrJsObject* natives = prJsObjectCreate(e->heap);
    for (const Native& n : kNatives) {
        PrJsObject* function = prJsObjectCreateFunction(e->realm, n.name, n.length, n.function, nullptr);
        prJsObjectDefine(e->heap, natives, n.name, prJsObjectValue(function), PrJsAttribute_All);
    }
    PrJsValue prelude = prJsUndefined();
    PrJsValue evaluator = prJsUndefined();
    PrJsValue args[2] = {prJsObjectValue(prJsRealmGlobal(e->realm)), prJsObjectValue(natives)};
    if (run(*e, kExpressionPrelude, &prelude)) {
        if (prJsCall(e->realm, prelude, prJsUndefined(), args, 2, &evaluator))
            e->evaluate = prJsRootCreate(e->heap, evaluator);
        else
            prJsExceptionTake(e->heap);
    }
    PrJsValue compile = prJsUndefined();
    if (run(*e, kCompile, &compile))
        e->compile = prJsRootCreate(e->heap, compile);
    prJsScopeEnd(e->heap, scope);
    return e;
}

// Returns the property's compiled expression, or null if it does not compile.
PrJsRoot* PR_NULLABLE functionFor(LottieExpressions& e, uint32_t property) {
    uint32_t& slot = e.functionOf.data[property];
    if (slot != kLottieNone)
        return e.functions.data[slot];
    const LottieAnimation& a = *e.animation;
    const LottieProperty& p = a.properties.data[property];
    PrJsRoot* compiled = nullptr;
    if (e.compile != nullptr) {
        uint32_t scope = prJsScopeBegin(e.heap);
        PrJsValue text = prJsString(e.heap, PrStringView{a.strings.data + p.expression, p.expressionSize});
        PrJsValue function = prJsUndefined();
        if (prJsCall(e.realm, prJsRootValue(e.compile), prJsUndefined(), &text, 1, &function))
            compiled = prJsRootCreate(e.heap, function);
        else
            prJsExceptionTake(e.heap);
        prJsScopeEnd(e.heap, scope);
    }
    slot = e.functions.count;
    e.functions.push(compiled);
    return compiled;
}

// Reads the result into `value`: a number, an array or a path of `dims` floats. Returns false for anything else.
bool readResult(LottieExpressions& e, PrJsValue answer, float* value, uint32_t dims) {
    if (prJsValueIsNumber(answer)) {
        value[0] = float(prJsValueNumber(answer));
        return true;
    }
    PrJsValue array = answer;
    bool isArray = false;
    if (!prJsValueIsArray(e.realm, answer, &isArray))
        return false;
    if (!isArray && prJsValueObject(answer) != nullptr &&
            (!prJsValueProperty(e.realm, answer, "$path", &array) || !prJsValueIsArray(e.realm, array, &isArray)))
        return false;
    if (!isArray)
        return false;
    PrJsValue count = prJsUndefined();
    uint32_t length = 0;
    if (!prJsValueProperty(e.realm, array, "length", &count) || !prJsValueToUint32(e.realm, count, &length))
        return false;
    for (uint32_t i = 0; i < length && i < dims; ++i) {
        PrJsValue item = prJsUndefined();
        double v = 0;
        if (!prJsValueIndex(e.realm, array, i, &item) || !prJsValueToNumber(e.realm, item, &v))
            return false;
        value[i] = float(v);
    }
    return true;
}

// Evaluates the property's expression into `value`, which holds the keyframe value on entry. Returns false if the
// expression does not evaluate, and then leaves `value` unchanged.
bool evaluate(LottieExpressions& e, uint32_t property, double frame, float* value) {
    const LottieAnimation& a = *e.animation;
    const LottieProperty& p = a.properties.data[property];
    PrJsRoot* function = functionFor(e, property);
    if (function == nullptr || e.evaluate == nullptr)
        return false;
    uint32_t scope = prJsScopeBegin(e.heap);
    PrJsValue args[4] = {
        prJsRootValue(function),
        prJsNumber(double(p.node)),
        prJsNumber(secondsOf(a, frame)),
        floatsValue(e.realm, value, p.dims, a.nodes.data[p.node].role),
    };
    // The value is read into a copy, so that one that does not read leaves `value` as it was.
    RawArray<float> read;
    read.resize(p.dims);
    prMemCopy(read.data, value, p.dims * sizeof(float));
    PrJsValue answer = prJsUndefined();
    bool ok = prJsCall(e.realm, prJsRootValue(e.evaluate), prJsUndefined(), args, 4, &answer) &&
        !prJsValueIsUndefined(answer) && readResult(e, answer, read.data, p.dims);
    if (prJsExceptionPending(e.heap))
        prJsExceptionTake(e.heap);
    if (ok)
        prMemCopy(value, read.data, p.dims * sizeof(float));
    read.reset();
    prJsScopeEnd(e.heap, scope);
    return ok;
}

} // namespace

bool lottieExpressionEvaluate(const LottieAnimation& a, uint32_t property, double frame, float* value) {
    const LottieProperty& p = a.properties.data[property];
    if (p.expression == kLottieNone || p.node == kLottieNone)
        return false;
    if (a.expressions == nullptr)
        a.expressions = create(a);
    LottieExpressions& e = *a.expressions;
    if (e.valueOf.data[property] != kLottieNone && e.frameOf.data[property] == frame) {
        if (e.answered.data[property] != 0)
            prMemCopy(value, e.values.data + e.valueOf.data[property], p.dims * sizeof(float));
        return e.answered.data[property] != 0;
    }
    bool read = evaluate(e, property, frame, value);
    if (e.valueOf.data[property] == kLottieNone) {
        e.valueOf.data[property] = e.values.count;
        for (uint32_t i = 0; i < p.dims; ++i)
            e.values.push(0);
    }
    e.frameOf.data[property] = frame;
    e.answered.data[property] = read ? 1 : 0;
    if (read)
        prMemCopy(e.values.data + e.valueOf.data[property], value, p.dims * sizeof(float));
    return read;
}

void lottieExpressionsDestroy(LottieExpressions* PR_NULLABLE expressions) {
    if (expressions == nullptr)
        return;
    LottieExpressions& e = *expressions;
    for (uint32_t i = 0; i < e.functions.count; ++i)
        prJsRootDestroy(e.functions.data[i]);
    e.functions.reset();
    e.functionOf.reset();
    e.frameOf.reset();
    e.valueOf.reset();
    e.answered.reset();
    e.values.reset();
    prJsRootDestroy(e.compile);
    prJsRootDestroy(e.evaluate);
    prJsHeapDestroy(e.heap);
    prClockDestroy(e.clock);
    prMemoryFree(expressions);
}

} // namespace pr_impl
