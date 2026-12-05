// The 2D rendering context of a canvas in lib/js (pr/canvas_js.h). A context's wrapper keeps its canvas's, whose
// element owns the context. A gradient and a pattern are reference counted, a path belongs to its wrapper, and an
// ImageData's wrapper holds its array of pixels.

#include "pr/canvas_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/html.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

PR_ASSUME_NONNULL_BEGIN

struct PrCanvasJs {
    PrDomJs* dom;
    PrJsRealm* realm;
};

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of a context's wrapper, its canvas's wrapper, and of an ImageData's, its array of pixels.
constexpr uint32_t kInternalCanvas = 0;
constexpr uint32_t kInternalData = 0;

PrCanvasJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrCanvasJs*>(context);
}

PrJsValue text(PrJsCall* call, PrStringView value) {
    return prJsString(prJsRealmHeap(prJsCallRealm(call)), value);
}

bool typeError(PrJsCall* call, PrStringView message) {
    return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, message);
}

bool domException(PrJsCall* call, PrStringView name) {
    return prWebIdlJsThrow(prJsCallRealm(call), name, "");
}

// ---------------------------------------------------------------------------------------------------------------------
// Conversions

// An IDL enumeration's value (webidl/#js-enumeration), as its index in `names`, or -1 for a string that names none.
bool readEnum(PrJsCall* call, PrJsValue value, const PrStringView* names, uint32_t count, int32_t* out) {
    PrStringView name = {};
    if (!prJsValueToString(prJsCallRealm(call), value, &name))
        return false;
    *out = -1;
    for (uint32_t i = 0; i < count; ++i) {
        if (name == names[i])
            *out = int32_t(i);
    }
    return true;
}

// An enumeration's value that a dictionary member or an argument must name, as readEnum reads it.
bool requireEnum(PrJsRealm* realm, PrJsValue value, const PrStringView* names, uint32_t count, int32_t* out) {
    PrStringView name = {};
    if (!prJsValueToString(realm, value, &name))
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (name == names[i]) {
            *out = int32_t(i);
            return true;
        }
    }
    return prJsThrowError(realm, PrJsErrorKind_TypeError, "the value is not one of the enumeration's values");
}

// `count` unrestricted doubles from argument `first` on (webidl/#js-unrestricted-double).
bool readNumbers(PrJsCall* call, uint32_t first, uint32_t count, double* out) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, first + i), &out[i]))
            return false;
    }
    return true;
}

// `count` doubles, which must be finite (webidl/#js-double).
bool readFinite(PrJsCall* call, uint32_t count, double* out) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!webIdlJsToDouble(prJsCallRealm(call), prJsCallArg(call, i), true, &out[i]))
            return false;
    }
    return true;
}

// A long with [EnforceRange] (webidl/#EnforceRange): a finite number, truncated, in range.
bool enforceLong(PrJsCall* call, PrJsValue value, int32_t* out) {
    double number = 0;
    if (!prJsValueToNumber(prJsCallRealm(call), value, &number))
        return false;
    if (!prF64IsFinite(number))
        return typeError(call, "The value is not a finite number");
    number = prF64Trunc(number);
    if (number < -2147483648.0 || number > 2147483647.0)
        return typeError(call, "The value is out of range");
    *out = int32_t(number);
    return true;
}

bool enforceLongs(PrJsCall* call, uint32_t first, uint32_t count, int32_t* out) {
    for (uint32_t i = 0; i < count; ++i) {
        if (!enforceLong(call, prJsCallArg(call, first + i), &out[i]))
            return false;
    }
    return true;
}

// Whether argument `index` is given and not undefined, as an optional argument is.
bool given(PrJsCall* call, uint32_t index) {
    return index < prJsCallArgCount(call) && !prJsValueIsUndefined(prJsCallArg(call, index));
}

PrDAffine2 affineOf(const PrDomMatrix& m) {
    return PrDAffine2{m.m[0], m.m[1], m.m[4], m.m[5], m.m[12], m.m[13]};
}

// The names of the IDL enumerations that the binding converts, in the order of the C enumerations they map to.
constexpr PrStringView kFillRules[] = {"nonzero", "evenodd"};
constexpr PrStringView kLineCaps[] = {"butt", "round", "square"};
constexpr PrStringView kLineJoins[] = {"round", "bevel", "miter"};
constexpr PrStringView kSmoothingQualities[] = {"low", "medium", "high"};
constexpr PrStringView kColorTypes[] = {"unorm8", "float16"};
constexpr PrStringView kPixelFormats[] = {"rgba-unorm8", "rgba-float16"};
constexpr PrStringView kRepetitions[] = {"repeat", "repeat-x", "repeat-y", "no-repeat"};
constexpr PrStringView kTextAligns[] = {"start", "end", "left", "right", "center"};
constexpr PrStringView kTextBaselines[] = {"top", "hanging", "middle", "alphabetic", "ideographic", "bottom"};
constexpr PrStringView kDirections[] = {"ltr", "rtl", "inherit"};
constexpr PrStringView kFontKernings[] = {"auto", "normal", "none"};
constexpr PrStringView kFontStretches[] = {
    "ultra-condensed", "extra-condensed", "condensed", "semi-condensed", "normal", "semi-expanded", "expanded",
    "extra-expanded", "ultra-expanded",
};
constexpr PrStringView kFontVariantCaps[] = {
    "normal", "small-caps", "all-small-caps", "petite-caps", "all-petite-caps", "unicase", "titling-caps",
};
constexpr PrStringView kTextRenderings[] = {"auto", "optimizeSpeed", "optimizeLegibility", "geometricPrecision"};

// The PredefinedColorSpace enumeration (html/#predefinedcolorspace).
constexpr PrStringView kColorSpaceNames[] = {"srgb", "display-p3"};
constexpr PrColorSpace kColorSpaces[] = {PrColorSpace_Srgb, PrColorSpace_DisplayP3};

PrStringView colorSpaceName(PrColorSpace space) {
    return space == PrColorSpace_DisplayP3 ? "display-p3" : "srgb";
}

// An optional CanvasFillRule argument, nonzero if it is not given.
bool readFillRule(PrJsCall* call, uint32_t index, PrPathFillRule* out) {
    *out = PrPathFillRule_NonZero;
    if (!given(call, index))
        return true;
    int32_t rule = 0;
    if (!requireEnum(prJsCallRealm(call), prJsCallArg(call, index), kFillRules, countOf(kFillRules), &rule))
        return false;
    *out = PrPathFillRule(rule);
    return true;
}

// Reads a dictionary member that names an enumeration's value, which it writes, if it is present.
bool memberEnum(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, const PrStringView* names, uint32_t count,
        int32_t* out, bool* present) {
    PrJsValue member = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &member))
        return false;
    *present = !prJsValueIsUndefined(member);
    return !*present || requireEnum(realm, member, names, count, out);
}

bool memberBool(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, bool* out) {
    PrJsValue member = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &member))
        return false;
    if (!prJsValueIsUndefined(member))
        *out = prJsValueToBoolean(member);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// ImageData (html/#imagedata)

constexpr PrJsHostClass kImageDataClass = {
    .name = "ImageData",
    .releaseFn = [](void* handle) { prMemoryFree(handle); },
};

// The ImageDataSettings dictionary (html/#imagedatasettings). `hasColorSpace` is set if it names a color space.
struct ImageDataSettings {
    PrColorSpace colorSpace;
    PrCanvasPixelFormat format;
    bool hasColorSpace;
};

bool readImageDataSettings(PrJsRealm* realm, PrJsValue value, ImageDataSettings* out) {
    *out = {.colorSpace = PrColorSpace_Srgb, .format = PrCanvasPixelFormat_RgbaUnorm8, .hasColorSpace = false};
    if (prJsValueIsUndefined(value) || prJsValueIsNull(value))
        return true;
    if (prJsValueObject(value) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "ImageDataSettings must be a dictionary");
    int32_t space = 0;
    int32_t format = 0;
    bool formatGiven = false;
    if (!memberEnum(realm, value, "colorSpace", kColorSpaceNames, countOf(kColorSpaceNames), &space,
            &out->hasColorSpace) ||
            !memberEnum(realm, value, "pixelFormat", kPixelFormats, countOf(kPixelFormats), &format, &formatGiven))
        return false;
    if (out->hasColorSpace)
        out->colorSpace = kColorSpaces[space];
    if (formatGiven)
        out->format = PrCanvasPixelFormat(format);
    return true;
}

// A new ImageData of `extent` pixels in `settings`' format, and its color space or else `space`
// (html/#initialize-an-imagedata-object), whose pixels are `array`, or new transparent black pixels if it is undefined:
// a Uint8ClampedArray of an rgba-unorm8 format, and a Float16Array of an rgba-float16 one.
bool newImageData(PrJsCall* call, PrUVec2 extent, const ImageDataSettings& settings, PrColorSpace space,
        PrJsValue array, PrJsObject** out) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (prJsValueIsUndefined(array)) {
        uint64_t bytes = uint64_t(extent.x) * extent.y * prCanvasPixelFormatSize(settings.format);
        if (bytes > 0x7fffffffu)
            return prJsThrowError(realm, PrJsErrorKind_RangeError, "The image data is too large");
        RawArray<uint8_t> zeros = {};
        zeros.resize(uint32_t(bytes));
        for (uint32_t i = 0; i < zeros.count; ++i)
            zeros.data[i] = 0;
        bool unorm = settings.format == PrCanvasPixelFormat_RgbaUnorm8;
        array = prJsObjectValue(prJsObjectCreateTypedArray(realm,
            unorm ? PrJsTypedArrayType_Uint8Clamped : PrJsTypedArrayType_Float16, PrByteView{zeros.data, zeros.count}));
        zeros.reset();
    }
    PrCanvasImageData* data = allocZeroed<PrCanvasImageData>();
    *data = {
        .extent = extent,
        .format = settings.format,
        .colorSpace = settings.hasColorSpace ? settings.colorSpace : space,
    };
    *out = prJsWrap(realm, &kImageDataClass, data);
    prJsWrapperSetInternal(*out, kInternalData, array);
    return true;
}

// The pixels of an ImageData's array, or null with an InvalidStateError thrown if its buffer is detached or no longer
// holds every pixel, as a resizable buffer that shrank does not.
void* PR_NULLABLE imageDataPixels(PrJsCall* call, PrJsObject* imageData) {
    const PrCanvasImageData* image = static_cast<const PrCanvasImageData*>(prJsWrapperHandle(imageData));
    uint8_t* data = nullptr;
    size_t size = 0;
    uint64_t needed = uint64_t(image->extent.x) * image->extent.y * prCanvasPixelFormatSize(image->format);
    if (!prJsTypedArrayBytes(prJsWrapperInternal(imageData, kInternalData), &data, &size) || data == nullptr || size < needed) {
        domException(call, "InvalidStateError");
        return nullptr;
    }
    return data;
}

PrCanvasImageData* PR_NULLABLE imageDataOf(PrJsCall* call, PrJsValue value) {
    void* handle = prJsValueHandle(value, &kImageDataClass);
    if (handle == nullptr)
        typeError(call, "The argument is not an ImageData");
    return static_cast<PrCanvasImageData*>(handle);
}

// ImageData(sw, sh, settings) and ImageData(data, sw, sh, settings) (html/#dom-imagedata).
bool imageDataConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(call, "ImageData must be called with new");
    PrJsValue first = prJsCallArg(call, 0);
    PrJsTypedArrayType type = PrJsTypedArrayType_Int8;
    PrJsObject* object = nullptr;
    if (prJsTypedArrayType(first, &type) &&
            (type == PrJsTypedArrayType_Uint8Clamped || type == PrJsTypedArrayType_Float16)) {
        uint32_t width = 0;
        uint32_t height = 0;
        ImageDataSettings settings = {};
        bool heightGiven = given(call, 2);
        if (!prJsValueToUint32(realm, prJsCallArg(call, 1), &width) ||
                (heightGiven && !prJsValueToUint32(realm, prJsCallArg(call, 2), &height)) ||
                !readImageDataSettings(realm, prJsCallArg(call, 3), &settings))
            return false;
        PrByteView bytes = {};
        if (!prJsValueBytes(first, false, &bytes))
            return typeError(call, "the data's buffer is shared");
        uint32_t pixelSize = prCanvasPixelFormatSize(settings.format);
        if (bytes.size == 0 || bytes.size % pixelSize != 0)
            return domException(call, "InvalidStateError");
        size_t pixels = bytes.size / pixelSize;
        if (width == 0 || pixels % width != 0 || (heightGiven && pixels / width != height))
            return domException(call, "IndexSizeError");
        // The array's type is the format's.
        if ((type == PrJsTypedArrayType_Uint8Clamped) != (settings.format == PrCanvasPixelFormat_RgbaUnorm8))
            return domException(call, "InvalidStateError");
        if (!newImageData(call, PrUVec2{width, uint32_t(pixels / width)}, settings, PrColorSpace_Srgb, first, &object))
            return false;
        return prJsCallReturn(call, prJsObjectValue(object));
    }
    uint32_t width = 0;
    uint32_t height = 0;
    ImageDataSettings settings = {};
    if (!prJsValueToUint32(realm, first, &width) || !prJsValueToUint32(realm, prJsCallArg(call, 1), &height) ||
            !readImageDataSettings(realm, prJsCallArg(call, 2), &settings))
        return false;
    if (width == 0 || height == 0)
        return domException(call, "IndexSizeError");
    if (!newImageData(call, PrUVec2{width, height}, settings, PrColorSpace_Srgb, prJsUndefined(), &object))
        return false;
    return prJsCallReturn(call, prJsObjectValue(object));
}

PrCanvasImageData* PR_NULLABLE thisImageData(PrJsCall* call) {
    return static_cast<PrCanvasImageData*>(prJsCallThisHandle(call, &kImageDataClass));
}

template <bool Height>
bool imageDataExtent(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvasImageData* data = thisImageData(call);
    return data != nullptr && prJsCallReturn(call, prJsNumber(Height ? data->extent.y : data->extent.x));
}

bool imageDataData(void* PR_NULLABLE, PrJsCall* call) {
    if (thisImageData(call) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), kInternalData));
}

bool imageDataPixelFormat(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvasImageData* data = thisImageData(call);
    return data != nullptr && prJsCallReturn(call, text(call, kPixelFormats[data->format]));
}

bool imageDataColorSpace(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvasImageData* data = thisImageData(call);
    return data != nullptr && prJsCallReturn(call, text(call, colorSpaceName(data->colorSpace)));
}

constexpr PrJsMember kImageDataMembers[] = {
    jsAttribute("width", imageDataExtent<false>),
    jsAttribute("height", imageDataExtent<true>),
    jsAttribute("data", imageDataData),
    jsAttribute("pixelFormat", imageDataPixelFormat),
    jsAttribute("colorSpace", imageDataColorSpace),
};

// ---------------------------------------------------------------------------------------------------------------------
// TextMetrics (html/#textmetrics)

constexpr PrJsHostClass kTextMetricsClass = {
    .name = "TextMetrics",
    .releaseFn = [](void* handle) { prMemoryFree(handle); },
};

template <double PrCanvasTextMetrics::* Member>
bool textMetric(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvasTextMetrics* metrics = static_cast<PrCanvasTextMetrics*>(prJsCallThisHandle(call, &kTextMetricsClass));
    return metrics != nullptr && prJsCallReturn(call, prJsNumber(metrics->*Member));
}

constexpr PrJsMember kTextMetricsMembers[] = {
    jsAttribute("width", textMetric<&PrCanvasTextMetrics::width>),
    jsAttribute("actualBoundingBoxLeft", textMetric<&PrCanvasTextMetrics::actualBoundingBoxLeft>),
    jsAttribute("actualBoundingBoxRight", textMetric<&PrCanvasTextMetrics::actualBoundingBoxRight>),
    jsAttribute("fontBoundingBoxAscent", textMetric<&PrCanvasTextMetrics::fontBoundingBoxAscent>),
    jsAttribute("fontBoundingBoxDescent", textMetric<&PrCanvasTextMetrics::fontBoundingBoxDescent>),
    jsAttribute("actualBoundingBoxAscent", textMetric<&PrCanvasTextMetrics::actualBoundingBoxAscent>),
    jsAttribute("actualBoundingBoxDescent", textMetric<&PrCanvasTextMetrics::actualBoundingBoxDescent>),
    jsAttribute("emHeightAscent", textMetric<&PrCanvasTextMetrics::emHeightAscent>),
    jsAttribute("emHeightDescent", textMetric<&PrCanvasTextMetrics::emHeightDescent>),
    jsAttribute("hangingBaseline", textMetric<&PrCanvasTextMetrics::hangingBaseline>),
    jsAttribute("alphabeticBaseline", textMetric<&PrCanvasTextMetrics::alphabeticBaseline>),
    jsAttribute("ideographicBaseline", textMetric<&PrCanvasTextMetrics::ideographicBaseline>),
};

// ---------------------------------------------------------------------------------------------------------------------
// CanvasGradient, CanvasPattern and Path2D

constexpr PrJsHostClass kGradientClass = {
    .name = "CanvasGradient",
    .retainFn = [](void* handle) { prCanvasGradientRetain(static_cast<PrCanvasGradient*>(handle)); },
    .releaseFn = [](void* handle) { prCanvasGradientRelease(static_cast<PrCanvasGradient*>(handle)); },
};

constexpr PrJsHostClass kPatternClass = {
    .name = "CanvasPattern",
    .retainFn = [](void* handle) { prCanvasPatternRetain(static_cast<PrCanvasPattern*>(handle)); },
    .releaseFn = [](void* handle) { prCanvasPatternRelease(static_cast<PrCanvasPattern*>(handle)); },
};

constexpr PrJsHostClass kPathClass = {
    .name = "Path2D",
    .releaseFn = [](void* handle) { prCanvasPath2DDestroy(static_cast<PrCanvasPath2D*>(handle)); },
};

// The wrapper of a gradient or a pattern, which takes the caller's reference.
template <const PrJsHostClass* Class, typename Handle, void (*Release)(Handle* PR_NULLABLE)>
PrJsValue wrapCounted(PrJsCall* call, Handle* handle) {
    PrJsValue value = prJsObjectValue(prJsWrap(prJsCallRealm(call), Class, handle));
    Release(handle);
    return value;
}

bool addColorStop(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvasGradient* gradient = static_cast<PrCanvasGradient*>(prJsCallThisHandle(call, &kGradientClass));
    double offset = 0;
    PrStringView color = {};
    if (gradient == nullptr || !readFinite(call, 1, &offset) ||
            !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 1), &color))
        return false;
    switch (prCanvasGradientAddColorStop(gradient, offset, color)) {
        case PrStatus_Ok: return true;
        case PrStatus_OutOfRange: return domException(call, "IndexSizeError");
        default: return domException(call, "SyntaxError");
    }
}

bool patternSetTransform(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvasPattern* pattern = static_cast<PrCanvasPattern*>(prJsCallThisHandle(call, &kPatternClass));
    PrDomMatrix matrix = {};
    if (pattern == nullptr || !prDomJsMatrix2DInitRead(prJsCallRealm(call), prJsCallArg(call, 0), &matrix))
        return false;
    prCanvasPatternSetTransform(pattern, affineOf(matrix));
    return true;
}

PrCanvasPath2D* PR_NULLABLE pathOf(PrJsValue value) {
    return static_cast<PrCanvasPath2D*>(prJsValueHandle(value, &kPathClass));
}

// Path2D(path) (html/#dom-path2d): a copy of a Path2D, the path that SVG path data describes, or an empty path.
bool pathConstruct(void* PR_NULLABLE, PrJsCall* call) {
    if (!prJsCallIsConstruct(call))
        return typeError(call, "Path2D must be called with new");
    PrCanvasPath2D* path = nullptr;
    if (!given(call, 0)) {
        path = prCanvasPath2DCreate();
    } else if (PrCanvasPath2D* other = pathOf(prJsCallArg(call, 0))) {
        path = prCanvasPath2DCreateCopy(other);
    } else {
        PrStringView data = {};
        if (!prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &data))
            return false;
        path = prCanvasPath2DCreateFromPathData(data);
    }
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(prJsCallRealm(call), &kPathClass, path)));
}

bool addPath(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvasPath2D* path = static_cast<PrCanvasPath2D*>(prJsCallThisHandle(call, &kPathClass));
    if (path == nullptr)
        return false;
    PrCanvasPath2D* other = pathOf(prJsCallArg(call, 0));
    if (other == nullptr)
        return typeError(call, "Expected a Path2D");
    PrDomMatrix matrix = {};
    if (!prDomJsMatrix2DInitRead(prJsCallRealm(call), prJsCallArg(call, 1), &matrix))
        return false;
    prCanvasPath2DAddPath(path, other, affineOf(matrix));
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// CanvasPath (html/#canvaspath), on either object that has a path

constexpr PrJsHostClass kContextClass = {.name = "CanvasRenderingContext2D", .releaseFn = [](void*) {}};

// The methods of CanvasPath on objects of `Handle`, and their class.
template <typename Handle>
struct PathMethods {
    const PrJsHostClass* hostClass;
    void (*closePath)(Handle*);
    void (*moveTo)(Handle*, double, double);
    void (*lineTo)(Handle*, double, double);
    void (*quadraticCurveTo)(Handle*, double, double, double, double);
    void (*bezierCurveTo)(Handle*, double, double, double, double, double, double);
    PrStatus (*arcTo)(Handle*, double, double, double, double, double);
    void (*rect)(Handle*, double, double, double, double);
    PrStatus (*roundRect)(Handle*, double, double, double, double, const PrDVec2* PR_NULLABLE, uint32_t);
    PrStatus (*arc)(Handle*, double, double, double, double, double, bool);
    PrStatus (*ellipse)(Handle*, double, double, double, double, double, double, double, bool);
};

constexpr PathMethods<PrCanvasPath2D> kPathMethods = {
    &kPathClass, prCanvasPath2DClosePath, prCanvasPath2DMoveTo, prCanvasPath2DLineTo, prCanvasPath2DQuadraticCurveTo,
    prCanvasPath2DBezierCurveTo, prCanvasPath2DArcTo, prCanvasPath2DRect, prCanvasPath2DRoundRect, prCanvasPath2DArc,
    prCanvasPath2DEllipse,
};

constexpr PathMethods<PrCanvas> kContextMethods = {
    &kContextClass, prCanvasClosePath, prCanvasMoveTo, prCanvasLineTo, prCanvasQuadraticCurveTo, prCanvasBezierCurveTo,
    prCanvasArcTo, prCanvasRect, prCanvasRoundRect, prCanvasArc, prCanvasEllipse,
};

template <typename Handle, const PathMethods<Handle>* Methods>
Handle* PR_NULLABLE pathTarget(PrJsCall* call) {
    return static_cast<Handle*>(prJsCallThisHandle(call, Methods->hostClass));
}

// A path method's status: an IndexSizeError for a negative radius.
bool pathStatus(PrJsCall* call, PrStatus status) {
    return status == PrStatus_Ok || domException(call, "IndexSizeError");
}

template <typename Handle, const PathMethods<Handle>* Methods>
bool closePath(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    if (target == nullptr)
        return false;
    Methods->closePath(target);
    return true;
}

template <typename Handle, const PathMethods<Handle>* Methods, bool Line>
bool pointTo(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    double n[2];
    if (target == nullptr || !readNumbers(call, 0, 2, n))
        return false;
    (Line ? Methods->lineTo : Methods->moveTo)(target, n[0], n[1]);
    return true;
}

template <typename Handle, const PathMethods<Handle>* Methods>
bool quadraticCurveTo(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    double n[4];
    if (target == nullptr || !readNumbers(call, 0, 4, n))
        return false;
    Methods->quadraticCurveTo(target, n[0], n[1], n[2], n[3]);
    return true;
}

template <typename Handle, const PathMethods<Handle>* Methods>
bool bezierCurveTo(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    double n[6];
    if (target == nullptr || !readNumbers(call, 0, 6, n))
        return false;
    Methods->bezierCurveTo(target, n[0], n[1], n[2], n[3], n[4], n[5]);
    return true;
}

template <typename Handle, const PathMethods<Handle>* Methods>
bool arcTo(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    double n[5];
    if (target == nullptr || !readNumbers(call, 0, 5, n))
        return false;
    return pathStatus(call, Methods->arcTo(target, n[0], n[1], n[2], n[3], n[4]));
}

template <typename Handle, const PathMethods<Handle>* Methods>
bool rect(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    double n[4];
    if (target == nullptr || !readNumbers(call, 0, 4, n))
        return false;
    Methods->rect(target, n[0], n[1], n[2], n[3]);
    return true;
}

// A radius of roundRect: a number, or a DOMPointInit, whose x and y are the corner's radii.
bool readRadius(PrJsRealm* realm, PrJsValue value, PrDVec2* out) {
    if (prJsValueObject(value) != nullptr) {
        PrDomPoint point = {};
        if (!prDomJsPointInitRead(realm, value, &point))
            return false;
        *out = PrDVec2{point.x, point.y};
        return true;
    }
    double radius = 0;
    if (!prJsValueToNumber(realm, value, &radius))
        return false;
    *out = PrDVec2{radius, radius};
    return true;
}

struct Radii {
    PrJsRealm* realm;
    RawArray<PrDVec2> radii;
};

bool readRadiusItem(void* PR_NULLABLE context, PrJsValue item) {
    Radii* radii = static_cast<Radii*>(context);
    PrDVec2 radius = {};
    if (!readRadius(radii->realm, item, &radius))
        return false;
    radii->radii.push(radius);
    return true;
}

// roundRect(x, y, w, h, radii), whose radii are a number, a DOMPointInit, or a sequence of them (webidl/#js-union), and
// 0 by default.
template <typename Handle, const PathMethods<Handle>* Methods>
bool roundRect(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    double n[4];
    if (target == nullptr || !readNumbers(call, 0, 4, n))
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue value = prJsCallArg(call, 4);
    Radii radii = {.realm = realm, .radii = {}};
    PrJsValue method = prJsUndefined();
    bool ok = prJsValueObject(value) == nullptr || prJsValueMethod(realm, value, PrJsWellKnownSymbol_Iterator, &method);
    if (ok && (prJsValueIsUndefined(method) || prJsValueIsNull(method))) {
        PrDVec2 radius = {};
        ok = prJsValueIsUndefined(value) || readRadius(realm, value, &radius);
        radii.radii.push(radius);
    } else if (ok) {
        ok = prJsValueIterate(realm, value, method, readRadiusItem, &radii);
    }
    PrStatus status = PrStatus_Ok;
    if (ok)
        status = Methods->roundRect(target, n[0], n[1], n[2], n[3], radii.radii.data, radii.radii.count);
    radii.radii.reset();
    if (!ok)
        return false;
    return status == PrStatus_Ok || prJsThrowError(realm, PrJsErrorKind_RangeError, "The radii are not valid");
}

template <typename Handle, const PathMethods<Handle>* Methods>
bool arc(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    double n[5];
    if (target == nullptr || !readNumbers(call, 0, 5, n))
        return false;
    bool counterclockwise = prJsValueToBoolean(prJsCallArg(call, 5));
    return pathStatus(call, Methods->arc(target, n[0], n[1], n[2], n[3], n[4], counterclockwise));
}

template <typename Handle, const PathMethods<Handle>* Methods>
bool ellipse(void* PR_NULLABLE, PrJsCall* call) {
    Handle* target = pathTarget<Handle, Methods>(call);
    double n[7];
    if (target == nullptr || !readNumbers(call, 0, 7, n))
        return false;
    bool counterclockwise = prJsValueToBoolean(prJsCallArg(call, 7));
    return pathStatus(call, Methods->ellipse(target, n[0], n[1], n[2], n[3], n[4], n[5], n[6], counterclockwise));
}

// The members of CanvasPath, in IDL order, for objects of `Handle` whose methods are `Methods`.
#define PR_CANVAS_PATH(Handle, Methods)                                                                                \
    jsOperation("closePath", 0, closePath<Handle, &Methods>),                                                          \
        jsOperation("moveTo", 2, pointTo<Handle, &Methods, false>),                                                    \
        jsOperation("lineTo", 2, pointTo<Handle, &Methods, true>),                                                     \
        jsOperation("quadraticCurveTo", 4, quadraticCurveTo<Handle, &Methods>),                                        \
        jsOperation("bezierCurveTo", 6, bezierCurveTo<Handle, &Methods>),                                              \
        jsOperation("arcTo", 5, arcTo<Handle, &Methods>), jsOperation("rect", 4, rect<Handle, &Methods>),             \
        jsOperation("roundRect", 4, roundRect<Handle, &Methods>), jsOperation("arc", 5, arc<Handle, &Methods>),       \
        jsOperation("ellipse", 7, ellipse<Handle, &Methods>)

constexpr PrJsMember kGradientMembers[] = {jsOperation("addColorStop", 2, addColorStop)};
constexpr PrJsMember kPatternMembers[] = {jsOperation("setTransform", 0, patternSetTransform)};
constexpr PrJsMember kPathMembers[] = {
    jsOperation("addPath", 1, addPath),
    PR_CANVAS_PATH(PrCanvasPath2D, kPathMethods),
};

// ---------------------------------------------------------------------------------------------------------------------
// CanvasRenderingContext2D (html/#canvasrenderingcontext2d)

PrCanvas* PR_NULLABLE thisContext(PrJsCall* call) {
    return static_cast<PrCanvas*>(prJsCallThisHandle(call, &kContextClass));
}

PrJsValue contextCanvas(PrJsCall* call) {
    return prJsWrapperInternal(prJsCallThisWrapper(call), kInternalCanvas);
}

bool canvasAttribute(void* PR_NULLABLE, PrJsCall* call) {
    return thisContext(call) != nullptr && prJsCallReturn(call, contextCanvas(call));
}

bool getContextAttributes(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrCanvasSettings settings = prCanvasGetContextAttributes(canvas);
    PrJsObject* object = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    prJsObjectDefine(heap, object, "alpha", prJsBool(settings.alpha), PrJsAttribute_All);
    prJsObjectDefine(heap, object, "colorSpace", text(call, colorSpaceName(settings.colorSpace)), PrJsAttribute_All);
    prJsObjectDefine(heap, object, "colorType", text(call, kColorTypes[settings.colorType]), PrJsAttribute_All);
    prJsObjectDefine(heap, object, "desynchronized", prJsBool(settings.desynchronized), PrJsAttribute_All);
    prJsObjectDefine(heap, object, "willReadFrequently", prJsBool(settings.willReadFrequently), PrJsAttribute_All);
    return prJsCallReturn(call, prJsObjectValue(object));
}

// The methods that take no argument and return nothing: save, restore, reset, beginPath and resetTransform.
template <void (*Method)(PrCanvas*)>
bool noArguments(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    Method(canvas);
    return true;
}

bool isContextLost(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    return canvas != nullptr && prJsCallReturn(call, prJsBool(prCanvasIsContextLost(canvas)));
}

// --- CanvasTransform ---

template <void (*Method)(PrCanvas*, double, double)>
bool twoNumbers(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    double n[2];
    if (canvas == nullptr || !readNumbers(call, 0, 2, n))
        return false;
    Method(canvas, n[0], n[1]);
    return true;
}

bool rotate(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    double angle = 0;
    if (canvas == nullptr || !readNumbers(call, 0, 1, &angle))
        return false;
    prCanvasRotate(canvas, angle);
    return true;
}

bool transform(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    double n[6];
    if (canvas == nullptr || !readNumbers(call, 0, 6, n))
        return false;
    prCanvasTransform(canvas, PrDAffine2{n[0], n[1], n[2], n[3], n[4], n[5]});
    return true;
}

bool getTransform(void* PR_NULLABLE context, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrDAffine2 t = prCanvasGetTransform(canvas);
    double values[] = {t.a, t.b, t.c, t.d, t.e, t.f};
    PrDomMatrix matrix = {};
    prDomMatrixFromValues(values, 6, &matrix);
    return prJsCallReturn(call, prJsObjectValue(prDomJsMatrix(bindingOf(context)->dom, matrix)));
}

// setTransform(a, b, c, d, e, f) and setTransform(transform) (html/#dom-context-2d-settransform). Overload resolution
// takes the six numbers for six or more arguments, the dictionary for fewer than two, and throws for any other count.
bool setTransform(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    uint32_t count = prJsCallArgCount(call);
    if (count >= 6) {
        double n[6];
        if (!readNumbers(call, 0, 6, n))
            return false;
        prCanvasSetTransform(canvas, PrDAffine2{n[0], n[1], n[2], n[3], n[4], n[5]});
        return true;
    }
    if (count > 1)
        return typeError(call, "setTransform takes a matrix or six numbers");
    PrDomMatrix matrix = {};
    if (!prDomJsMatrix2DInitRead(prJsCallRealm(call), prJsCallArg(call, 0), &matrix))
        return false;
    prCanvasSetTransform(canvas, affineOf(matrix));
    return true;
}

// --- The attributes ---

template <double (*Get)(const PrCanvas*)>
bool numberAttribute(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    return canvas != nullptr && prJsCallReturn(call, prJsNumber(Get(canvas)));
}

template <void (*Set)(PrCanvas*, double)>
bool setNumberAttribute(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    double value = 0;
    if (canvas == nullptr || !prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    Set(canvas, value);
    return true;
}

double shadowOffsetX(const PrCanvas* canvas) {
    return prCanvasShadowOffset(canvas).x;
}

double shadowOffsetY(const PrCanvas* canvas) {
    return prCanvasShadowOffset(canvas).y;
}

void setShadowOffsetX(PrCanvas* canvas, double value) {
    prCanvasSetShadowOffset(canvas, PrDVec2{value, prCanvasShadowOffset(canvas).y});
}

void setShadowOffsetY(PrCanvas* canvas, double value) {
    prCanvasSetShadowOffset(canvas, PrDVec2{prCanvasShadowOffset(canvas).x, value});
}

template <PrStringView (*Get)(const PrCanvas*)>
bool stringAttribute(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    return canvas != nullptr && prJsCallReturn(call, text(call, Get(canvas)));
}

template <void (*Set)(PrCanvas*, PrStringView)>
bool setStringAttribute(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    PrStringView value = {};
    if (canvas == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    Set(canvas, value);
    return true;
}

bool imageSmoothingEnabled(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    return canvas != nullptr && prJsCallReturn(call, prJsBool(prCanvasImageSmoothingEnabled(canvas)));
}

bool setImageSmoothingEnabled(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    prCanvasSetImageSmoothingEnabled(canvas, prJsValueToBoolean(prJsCallArg(call, 0)));
    return true;
}

// An attribute of an IDL enumeration, of the values that `Names` names, whose setter ignores a value that names none
// (webidl/#js-attributes).
template <typename T, T (*Get)(const PrCanvas*), void (*Set)(PrCanvas*, T), const PrStringView* Names, uint32_t Count>
constexpr PrJsMember enumAttribute(PrStringView name) {
    return jsAttribute(name, [](void* PR_NULLABLE, PrJsCall* call) {
        PrCanvas* canvas = thisContext(call);
        return canvas != nullptr && prJsCallReturn(call, text(call, Names[Get(canvas)]));
    }, [](void* PR_NULLABLE, PrJsCall* call) {
        PrCanvas* canvas = thisContext(call);
        int32_t value = 0;
        if (canvas == nullptr || !readEnum(call, prJsCallArg(call, 0), Names, Count, &value))
            return false;
        if (value >= 0)
            Set(canvas, T(value));
        return true;
    });
}

#define PR_ENUM_ATTRIBUTE(name, Type, Get, Set, names)                                                                \
    enumAttribute<Type, Get, Set, names, uint32_t(countOf(names))>(name)

// --- CanvasFillStrokeStyles ---

// fillStyle and strokeStyle, by their role.
template <PrCanvasStyleRole Role>
bool style(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCanvasStyle value = prCanvasStyle(canvas, Role);
    switch (value.kind) {
        case PrCanvasStyleKind_Gradient:
            return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm, &kGradientClass, value.gradient)));
        case PrCanvasStyleKind_Pattern:
            return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm, &kPatternClass, value.pattern)));
        default: return prJsCallReturn(call, text(call, value.color));
    }
}

// The value is a (DOMString or CanvasGradient or CanvasPattern) (webidl/#js-union).
template <PrCanvasStyleRole Role>
bool setStyle(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrJsValue value = prJsCallArg(call, 0);
    if (PrCanvasGradient* gradient = static_cast<PrCanvasGradient*>(prJsValueHandle(value, &kGradientClass))) {
        prCanvasSetStyleGradient(canvas, Role, gradient);
        return true;
    }
    if (PrCanvasPattern* pattern = static_cast<PrCanvasPattern*>(prJsValueHandle(value, &kPatternClass))) {
        prCanvasSetStylePattern(canvas, Role, pattern);
        return true;
    }
    PrStringView color = {};
    if (!prJsValueToString(prJsCallRealm(call), value, &color))
        return false;
    prCanvasSetStyleColor(canvas, Role, color);
    return true;
}

bool createLinearGradient(void* PR_NULLABLE, PrJsCall* call) {
    double n[4];
    if (thisContext(call) == nullptr || !readFinite(call, 4, n))
        return false;
    PrCanvasGradient* gradient = prCanvasGradientCreateLinear(n[0], n[1], n[2], n[3]);
    return prJsCallReturn(call, wrapCounted<&kGradientClass, PrCanvasGradient,
        prCanvasGradientRelease>(call, gradient));
}

bool createRadialGradient(void* PR_NULLABLE, PrJsCall* call) {
    double n[6];
    if (thisContext(call) == nullptr || !readFinite(call, 6, n))
        return false;
    PrCanvasGradient* gradient = nullptr;
    if (prCanvasGradientCreateRadial(n[0], n[1], n[2], n[3], n[4], n[5], &gradient) != PrStatus_Ok)
        return domException(call, "IndexSizeError");
    return prJsCallReturn(call, wrapCounted<&kGradientClass, PrCanvasGradient,
        prCanvasGradientRelease>(call, gradient));
}

bool createConicGradient(void* PR_NULLABLE, PrJsCall* call) {
    double n[3];
    if (thisContext(call) == nullptr || !readFinite(call, 3, n))
        return false;
    PrCanvasGradient* gradient = prCanvasGradientCreateConic(n[0], n[1], n[2]);
    return prJsCallReturn(call, wrapCounted<&kGradientClass, PrCanvasGradient,
        prCanvasGradientRelease>(call, gradient));
}

// A CanvasImageSource argument (html/#canvasimagesource), checked for its usability (prHtmlCanvasImageSourceCheck). A
// value that is not a source throws a TypeError. The image argument's target, or null after a TypeError for a value
// that is no CanvasImageSource. Its usability is checked once the call's other arguments convert
// (html/#check-the-usability-of-the-image-argument).
PrDomEventTarget* PR_NULLABLE imageArgument(PrJsCall* call, PrJsValue value) {
    PrDomNode* node = prDomJsNodeFromValue(value);
    PrDomEventTarget* target = node != nullptr ? prDomNodeAsEventTarget(node) : nullptr;
    if (!prHtmlIsCanvasImageSource(target)) {
        typeError(call, "Expected a CanvasImageSource");
        return nullptr;
    }
    return target;
}

// createPattern(image, repetition), whose repetition is [LegacyNullToEmptyString], and empty for repeat.
bool createPattern(void* PR_NULLABLE, PrJsCall* call) {
    if (thisContext(call) == nullptr)
        return false;
    PrDomEventTarget* image = imageArgument(call, prJsCallArg(call, 0));
    if (image == nullptr)
        return false;
    PrJsValue repetitionValue = prJsCallArg(call, 1);
    PrStringView repetition = "";
    if (!prJsValueIsNull(repetitionValue) && !prJsValueToString(prJsCallRealm(call), repetitionValue, &repetition))
        return false;
    PrCanvasImageSource source = {};
    PrHtmlImageUsability usability = prHtmlCanvasImageSourceCheck(image, &source);
    if (usability == PrHtmlImageUsability_Broken)
        return domException(call, "InvalidStateError");
    if (usability == PrHtmlImageUsability_Bad)
        return prJsCallReturn(call, prJsNull());
    PrCanvasRepetition mode = PrCanvasRepetition_Repeat;
    bool known = repetition.size == 0;
    for (uint32_t i = 0; i < countOf(kRepetitions); ++i) {
        if (repetition == kRepetitions[i]) {
            mode = PrCanvasRepetition(i);
            known = true;
        }
    }
    if (!known) {
        prTextureSourceRelease(source.image);
        return domException(call, "SyntaxError");
    }
    PrCanvasPattern* pattern = prCanvasPatternCreate(&source, mode);
    prTextureSourceRelease(source.image);
    return prJsCallReturn(call, wrapCounted<&kPatternClass, PrCanvasPattern, prCanvasPatternRelease>(call, pattern));
}

// --- CanvasRect and CanvasDrawPath ---

template <void (*Method)(PrCanvas*, double, double, double, double)>
bool rectangle(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    double n[4];
    if (canvas == nullptr || !readNumbers(call, 0, 4, n))
        return false;
    Method(canvas, n[0], n[1], n[2], n[3]);
    return true;
}

// fill(fillRule) and fill(path, fillRule), and clip's likewise (html/#dom-context-2d-fill).
template <void (*Method)(PrCanvas*, const PrCanvasPath2D* PR_NULLABLE, PrPathFillRule)>
bool fillOrClip(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrCanvasPath2D* path = pathOf(prJsCallArg(call, 0));
    PrPathFillRule rule = PrPathFillRule_NonZero;
    if (!readFillRule(call, path != nullptr ? 1 : 0, &rule))
        return false;
    Method(canvas, path, rule);
    return true;
}

bool stroke(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrCanvasPath2D* path = pathOf(prJsCallArg(call, 0));
    if (prJsCallArgCount(call) > 0 && path == nullptr)
        return typeError(call, "Expected a Path2D");
    prCanvasStroke(canvas, path);
    return true;
}

// isPointInPath(x, y, fillRule) and isPointInPath(path, x, y, fillRule) (html/#dom-context-2d-ispointinpath).
bool isPointInPath(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrCanvasPath2D* path = pathOf(prJsCallArg(call, 0));
    uint32_t first = path != nullptr ? 1 : 0;
    double n[2];
    PrPathFillRule rule = PrPathFillRule_NonZero;
    if (!readNumbers(call, first, 2, n) || !readFillRule(call, first + 2, &rule))
        return false;
    return prJsCallReturn(call, prJsBool(prCanvasIsPointInPath(canvas, path, n[0], n[1], rule)));
}

bool isPointInStroke(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrCanvasPath2D* path = pathOf(prJsCallArg(call, 0));
    double n[2];
    if (!readNumbers(call, path != nullptr ? 1 : 0, 2, n))
        return false;
    return prJsCallReturn(call, prJsBool(prCanvasIsPointInStroke(canvas, path, n[0], n[1])));
}

// drawFocusIfNeeded(element) and drawFocusIfNeeded(path, element) (html/#dom-context-2d-drawfocusifneeded): the ring is
// drawn if the element is focused and is a descendant of the context's canvas.
bool drawFocusIfNeeded(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* context = thisContext(call);
    if (context == nullptr)
        return false;
    PrCanvasPath2D* path = pathOf(prJsCallArg(call, 0));
    if (path != nullptr && prJsCallArgCount(call) < 2)
        return typeError(call, "drawFocusIfNeeded takes an element after the path");
    PrDomNode* node = prDomJsNodeFromValue(prJsCallArg(call, path != nullptr ? 1 : 0));
    PrDomElement* element = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (element == nullptr)
        return typeError(call, "Expected an Element");
    PrDomNode* canvas = prDomJsNodeFromValue(contextCanvas(call));
    if (canvas == nullptr || canvas == node || !prDomNodeContains(canvas, node))
        return true;
    PrDomDocument* document = prDomNodeOwnerDocument(node);
    if (document == nullptr || prHtmlActiveElement(prDomDocumentAsNode(document)) != element)
        return true;
    prCanvasDrawFocusRing(context, path);
    return true;
}

// --- CanvasText ---

// fillText and strokeText (html/#dom-context-2d-filltext).
template <void (*Method)(PrCanvas*, PrStringView, double, double, const double* PR_NULLABLE)>
bool drawText(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    PrStringView value = {};
    double n[3];
    if (canvas == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value) || !readNumbers(call, 1, 2, n))
        return false;
    bool limited = given(call, 3);
    if (limited && !prJsValueToNumber(prJsCallRealm(call), prJsCallArg(call, 3), &n[2]))
        return false;
    Method(canvas, value, n[0], n[1], limited ? &n[2] : nullptr);
    return true;
}

bool measureText(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    PrStringView value = {};
    if (canvas == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    PrCanvasTextMetrics* metrics = allocZeroed<PrCanvasTextMetrics>();
    *metrics = prCanvasMeasureText(canvas, value);
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(prJsCallRealm(call), &kTextMetricsClass, metrics)));
}

// --- CanvasDrawImage ---

// drawImage with 3, 5 or 9 arguments (html/#dom-context-2d-drawimage). Overload resolution throws for any other count.
bool drawImage(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    uint32_t count = prJsCallArgCount(call) >= 9 ? 9 : prJsCallArgCount(call);
    if (count != 3 && count != 5 && count != 9)
        return typeError(call, "drawImage takes 3, 5 or 9 arguments");
    PrDomEventTarget* image = imageArgument(call, prJsCallArg(call, 0));
    double n[8];
    if (image == nullptr || !readNumbers(call, 1, count - 1, n))
        return false;
    // A non-finite argument draws nothing, before the image's usability is checked.
    for (uint32_t i = 0; i + 1 < count; ++i) {
        if (!prF64IsFinite(n[i]))
            return true;
    }
    PrCanvasImageSource source = {};
    PrHtmlImageUsability usability = prHtmlCanvasImageSourceCheck(image, &source);
    if (usability == PrHtmlImageUsability_Broken)
        return domException(call, "InvalidStateError");
    if (usability == PrHtmlImageUsability_Bad)
        return true;
    double sx = 0;
    double sy = 0;
    double sw = double(source.extent.x);
    double sh = double(source.extent.y);
    double dx = n[0];
    double dy = n[1];
    double dw = sw;
    double dh = sh;
    if (count == 5) {
        dw = n[2];
        dh = n[3];
    } else if (count == 9) {
        sx = n[0];
        sy = n[1];
        sw = n[2];
        sh = n[3];
        dx = n[4];
        dy = n[5];
        dw = n[6];
        dh = n[7];
    }
    prCanvasDrawImage(canvas, &source, sx, sy, sw, sh, dx, dy, dw, dh);
    prTextureSourceRelease(source.image);
    return true;
}

// --- CanvasImageData ---

PrColorSpace contextSpace(const PrCanvas* canvas) {
    return prCanvasGetContextAttributes(canvas).colorSpace;
}

// createImageData(sw, sh, settings) and createImageData(imagedata) (html/#dom-context-2d-createimagedata).
bool createImageData(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrJsObject* object = nullptr;
    if (prJsCallArgCount(call) == 1) {
        PrCanvasImageData* from = imageDataOf(call, prJsCallArg(call, 0));
        if (from == nullptr)
            return false;
        ImageDataSettings settings = {
            .colorSpace = contextSpace(canvas),
            .format = PrCanvasPixelFormat_RgbaUnorm8,
            .hasColorSpace = true,
        };
        if (!newImageData(call, from->extent, settings, settings.colorSpace, prJsUndefined(), &object))
            return false;
        return prJsCallReturn(call, prJsObjectValue(object));
    }
    int32_t n[2];
    ImageDataSettings settings = {};
    if (!enforceLongs(call, 0, 2, n) || !readImageDataSettings(prJsCallRealm(call), prJsCallArg(call, 2), &settings))
        return false;
    if (n[0] == 0 || n[1] == 0)
        return domException(call, "IndexSizeError");
    PrUVec2 extent{uint32_t(n[0] < 0 ? -int64_t(n[0]) : n[0]), uint32_t(n[1] < 0 ? -int64_t(n[1]) : n[1])};
    if (!newImageData(call, extent, settings, contextSpace(canvas), prJsUndefined(), &object))
        return false;
    return prJsCallReturn(call, prJsObjectValue(object));
}

bool getImageData(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    int32_t n[4];
    ImageDataSettings settings = {};
    if (canvas == nullptr || !enforceLongs(call, 0, 4, n) ||
            !readImageDataSettings(prJsCallRealm(call), prJsCallArg(call, 4), &settings))
        return false;
    if (n[2] == 0 || n[3] == 0)
        return domException(call, "IndexSizeError");
    if (!prCanvasIsOriginClean(canvas))
        return domException(call, "SecurityError");
    // A negative width or height counts from the far edge of the rectangle.
    int64_t x = n[0];
    int64_t y = n[1];
    int64_t w = n[2];
    int64_t h = n[3];
    if (w < 0) {
        x += w;
        w = -w;
    }
    if (h < 0) {
        y += h;
        h = -h;
    }
    if (x < INT32_MIN || y < INT32_MIN)
        return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_RangeError, "The rectangle is out of range");
    PrJsObject* object = nullptr;
    if (!newImageData(call, PrUVec2{uint32_t(w), uint32_t(h)}, settings, contextSpace(canvas), prJsUndefined(), &object))
        return false;
    void* pixels = imageDataPixels(call, object);
    if (pixels == nullptr)
        return false;
    void* handle = prJsValueHandle(prJsObjectValue(object), &kImageDataClass);
    PrCanvasImageData* data = static_cast<PrCanvasImageData*>(handle);
    prCanvasGetImageData(canvas, PrIVec2{int32_t(x), int32_t(y)}, data, pixels);
    return prJsCallReturn(call, prJsObjectValue(object));
}

// putImageData with 3 or 7 arguments (html/#dom-context-2d-putimagedata). Overload resolution throws for 4 to 6.
bool putImageData(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    uint32_t count = prJsCallArgCount(call);
    if (count > 3 && count < 7)
        return typeError(call, "putImageData takes 3 or 7 arguments");
    PrJsValue value = prJsCallArg(call, 0);
    PrCanvasImageData* data = imageDataOf(call, value);
    int32_t n[6];
    if (data == nullptr || !enforceLongs(call, 1, count >= 7 ? 6 : 2, n))
        return false;
    if (count < 7) {
        n[2] = 0;
        n[3] = 0;
        n[4] = int32_t(data->extent.x);
        n[5] = int32_t(data->extent.y);
    }
    void* pixels = imageDataPixels(call, prJsValueObject(value));
    if (pixels == nullptr)
        return false;
    prCanvasPutImageData(canvas, data, pixels, PrIVec2{n[0], n[1]}, n[2], n[3], n[4], n[5]);
    return true;
}

// --- CanvasPathDrawingStyles ---

struct Dashes {
    PrJsRealm* realm;
    RawArray<double> segments;
};

bool readDash(void* PR_NULLABLE context, PrJsValue item) {
    Dashes* dashes = static_cast<Dashes*>(context);
    double segment = 0;
    if (!prJsValueToNumber(dashes->realm, item, &segment))
        return false;
    dashes->segments.push(segment);
    return true;
}

bool setLineDash(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    Dashes dashes = {.realm = prJsCallRealm(call), .segments = {}};
    bool ok = prJsValueSequence(dashes.realm, prJsCallArg(call, 0), readDash, &dashes);
    if (ok)
        prCanvasSetLineDash(canvas, dashes.segments.data, dashes.segments.count);
    dashes.segments.reset();
    return ok;
}

bool getLineDash(void* PR_NULLABLE, PrJsCall* call) {
    PrCanvas* canvas = thisContext(call);
    if (canvas == nullptr)
        return false;
    PrJsObject* array = prJsObjectCreateArray(prJsCallRealm(call));
    const double* dashes = prCanvasGetLineDash(canvas);
    for (uint32_t i = 0; i < prCanvasLineDashCount(canvas); ++i)
        prJsArrayPush(array, prJsNumber(dashes[i]));
    return prJsCallReturn(call, prJsObjectValue(array));
}

constexpr PrJsMember kContextMembers[] = {
    jsAttribute("canvas", canvasAttribute),
    jsOperation("getContextAttributes", 0, getContextAttributes),
    jsOperation("save", 0, noArguments<prCanvasSave>),
    jsOperation("restore", 0, noArguments<prCanvasRestore>),
    jsOperation("reset", 0, noArguments<prCanvasReset>),
    jsOperation("isContextLost", 0, isContextLost),
    jsOperation("scale", 2, twoNumbers<prCanvasScale>),
    jsOperation("rotate", 1, rotate),
    jsOperation("translate", 2, twoNumbers<prCanvasTranslate>),
    jsOperation("transform", 6, transform),
    jsOperation("getTransform", 0, getTransform),
    jsOperation("setTransform", 0, setTransform),
    jsOperation("resetTransform", 0, noArguments<prCanvasResetTransform>),
    jsAttribute("globalAlpha", numberAttribute<prCanvasGlobalAlpha>, setNumberAttribute<prCanvasSetGlobalAlpha>),
    jsAttribute("globalCompositeOperation", stringAttribute<prCanvasGlobalCompositeOperation>,
        setStringAttribute<prCanvasSetGlobalCompositeOperation>),
    jsAttribute("imageSmoothingEnabled", imageSmoothingEnabled, setImageSmoothingEnabled),
    PR_ENUM_ATTRIBUTE("imageSmoothingQuality", PrCanvasImageSmoothingQuality, prCanvasImageSmoothingQuality,
        prCanvasSetImageSmoothingQuality, kSmoothingQualities),
    jsAttribute("strokeStyle", style<PrCanvasStyleRole_Stroke>, setStyle<PrCanvasStyleRole_Stroke>),
    jsAttribute("fillStyle", style<PrCanvasStyleRole_Fill>, setStyle<PrCanvasStyleRole_Fill>),
    jsOperation("createLinearGradient", 4, createLinearGradient),
    jsOperation("createRadialGradient", 6, createRadialGradient),
    jsOperation("createConicGradient", 3, createConicGradient),
    jsOperation("createPattern", 2, createPattern),
    jsAttribute("shadowOffsetX", numberAttribute<shadowOffsetX>, setNumberAttribute<setShadowOffsetX>),
    jsAttribute("shadowOffsetY", numberAttribute<shadowOffsetY>, setNumberAttribute<setShadowOffsetY>),
    jsAttribute("shadowBlur", numberAttribute<prCanvasShadowBlur>, setNumberAttribute<prCanvasSetShadowBlur>),
    jsAttribute("shadowColor", stringAttribute<prCanvasShadowColor>, setStringAttribute<prCanvasSetShadowColor>),
    jsAttribute("filter", stringAttribute<prCanvasFilter>, setStringAttribute<prCanvasSetFilter>),
    jsOperation("clearRect", 4, rectangle<prCanvasClearRect>),
    jsOperation("fillRect", 4, rectangle<prCanvasFillRect>),
    jsOperation("strokeRect", 4, rectangle<prCanvasStrokeRect>),
    jsOperation("beginPath", 0, noArguments<prCanvasBeginPath>),
    jsOperation("fill", 0, fillOrClip<prCanvasFill>),
    jsOperation("stroke", 0, stroke),
    jsOperation("drawFocusIfNeeded", 1, drawFocusIfNeeded),
    jsOperation("clip", 0, fillOrClip<prCanvasClip>),
    jsOperation("isPointInPath", 2, isPointInPath),
    jsOperation("isPointInStroke", 2, isPointInStroke),
    jsOperation("fillText", 3, drawText<prCanvasFillText>),
    jsOperation("strokeText", 3, drawText<prCanvasStrokeText>),
    jsOperation("measureText", 1, measureText),
    jsOperation("drawImage", 3, drawImage),
    jsOperation("createImageData", 1, createImageData),
    jsOperation("getImageData", 4, getImageData),
    jsOperation("putImageData", 3, putImageData),
    jsAttribute("lineWidth", numberAttribute<prCanvasLineWidth>, setNumberAttribute<prCanvasSetLineWidth>),
    PR_ENUM_ATTRIBUTE("lineCap", PrCanvasLineCap, prCanvasLineCap, prCanvasSetLineCap, kLineCaps),
    PR_ENUM_ATTRIBUTE("lineJoin", PrCanvasLineJoin, prCanvasLineJoin, prCanvasSetLineJoin, kLineJoins),
    jsAttribute("miterLimit", numberAttribute<prCanvasMiterLimit>, setNumberAttribute<prCanvasSetMiterLimit>),
    jsOperation("setLineDash", 1, setLineDash),
    jsOperation("getLineDash", 0, getLineDash),
    jsAttribute("lineDashOffset", numberAttribute<prCanvasLineDashOffset>,
        setNumberAttribute<prCanvasSetLineDashOffset>),
    jsAttribute("lang", stringAttribute<prCanvasLang>, setStringAttribute<prCanvasSetLang>),
    jsAttribute("font", stringAttribute<prCanvasFont>, setStringAttribute<prCanvasSetFont>),
    PR_ENUM_ATTRIBUTE("textAlign", PrCanvasTextAlign, prCanvasTextAlign, prCanvasSetTextAlign, kTextAligns),
    PR_ENUM_ATTRIBUTE("textBaseline", PrCanvasTextBaseline, prCanvasTextBaseline, prCanvasSetTextBaseline,
        kTextBaselines),
    PR_ENUM_ATTRIBUTE("direction", PrCanvasDirection, prCanvasDirection, prCanvasSetDirection, kDirections),
    jsAttribute("letterSpacing", stringAttribute<prCanvasLetterSpacing>, setStringAttribute<prCanvasSetLetterSpacing>),
    PR_ENUM_ATTRIBUTE("fontKerning", PrCanvasFontKerning, prCanvasFontKerning, prCanvasSetFontKerning, kFontKernings),
    PR_ENUM_ATTRIBUTE("fontStretch", PrCanvasFontStretch, prCanvasFontStretch, prCanvasSetFontStretch, kFontStretches),
    PR_ENUM_ATTRIBUTE("fontVariantCaps", PrCanvasFontVariantCaps, prCanvasFontVariantCaps, prCanvasSetFontVariantCaps,
        kFontVariantCaps),
    PR_ENUM_ATTRIBUTE("textRendering", PrCanvasTextRendering, prCanvasTextRendering, prCanvasSetTextRendering,
        kTextRenderings),
    jsAttribute("wordSpacing", stringAttribute<prCanvasWordSpacing>, setStringAttribute<prCanvasSetWordSpacing>),
    PR_CANVAS_PATH(PrCanvas, kContextMethods),
};

#undef PR_ENUM_ATTRIBUTE
#undef PR_CANVAS_PATH

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrCanvasJs* prCanvasJsCreate(PrDomJs* dom) {
    PrCanvasJs* binding = allocZeroed<PrCanvasJs>();
    binding->dom = dom;
    binding->realm = prDomJsRealm(dom);
    const PrJsClassDesc classes[] = {
        {
            .name = "CanvasRenderingContext2D",
            .hostClass = &kContextClass,
            .members = kContextMembers,
            .memberCount = countOf(kContextMembers),
        },
        {
            .name = "CanvasGradient",
            .hostClass = &kGradientClass,
            .members = kGradientMembers,
            .memberCount = countOf(kGradientMembers),
        },
        {
            .name = "CanvasPattern",
            .hostClass = &kPatternClass,
            .members = kPatternMembers,
            .memberCount = countOf(kPatternMembers),
        },
        {
            .name = "Path2D",
            .hostClass = &kPathClass,
            .constructor = pathConstruct,
            .members = kPathMembers,
            .memberCount = countOf(kPathMembers),
        },
        {
            .name = "ImageData",
            .hostClass = &kImageDataClass,
            .constructor = imageDataConstruct,
            .length = 2,
            .members = kImageDataMembers,
            .memberCount = countOf(kImageDataMembers),
        },
        {
            .name = "TextMetrics",
            .hostClass = &kTextMetricsClass,
            .members = kTextMetricsMembers,
            .memberCount = countOf(kTextMetricsMembers),
        },
    };
    for (const PrJsClassDesc& desc : classes)
        prJsRealmDefineClass(binding->realm, &desc, binding);
    return binding;
}

void prCanvasJsDestroy(PrCanvasJs* PR_NULLABLE binding) {
    prMemoryFree(binding);
}

bool prCanvasJsSettingsRead(PrJsRealm* realm, PrJsValue value, PrCanvasSettings* out) {
    *out = prCanvasSettingsDefault();
    if (prJsValueObject(value) == nullptr)
        return true;
    // The members, in lexicographic order (webidl/#js-dictionary).
    int32_t space = 0;
    int32_t type = 0;
    bool spaceGiven = false;
    bool typeGiven = false;
    if (!memberBool(realm, value, "alpha", &out->alpha) ||
            !memberEnum(realm, value, "colorSpace", kColorSpaceNames, countOf(kColorSpaceNames), &space, &spaceGiven) ||
            !memberEnum(realm, value, "colorType", kColorTypes, countOf(kColorTypes), &type, &typeGiven) ||
            !memberBool(realm, value, "desynchronized", &out->desynchronized) ||
            !memberBool(realm, value, "willReadFrequently", &out->willReadFrequently))
        return false;
    if (spaceGiven)
        out->colorSpace = kColorSpaces[space];
    if (typeGiven)
        out->colorType = PrCanvasColorType(type);
    return true;
}

PrJsObject* prCanvasJsContext(PrCanvasJs* binding, PrCanvas* context, PrJsObject* canvas) {
    PrJsObject* wrapper = prJsWrap(binding->realm, &kContextClass, context);
    prJsWrapperSetInternal(wrapper, kInternalCanvas, prJsObjectValue(canvas));
    return wrapper;
}

PR_ASSUME_NONNULL_END
