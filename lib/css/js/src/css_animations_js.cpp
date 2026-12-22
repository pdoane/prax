// Web Animations in lib/js (css_animations_js.h). A timeline's wrapper lives by its document's tree, so that a
// document's timeline is the same object while the document lives. An animation's wrapper keeps its current ready and
// finished promises, and the generations that they stand for. The animation is held for script while it runs in its
// document, so its promises settle and its handlers run whoever else holds it. Its wrapper keeps alive its effect and
// its timeline.

#include "css/js/src/css_animations_js.h"

#include "pr/ascii.h"
#include "pr/count_of.h"
#include "pr/css_animations.h"
#include "pr/css_view.h"
#include "pr/dom_js.h"
#include "pr/dom_js_binding.h"
#include "pr/float.h"
#include "pr/js_binding.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/webidl_js.h"

#include "css/js/src/css_js_lifetime.h"
#include "css/js/src/css_typed_om_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

PrCssJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrCssJs*>(context);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

// A nullable double, of which NaN is null. The model's times and progress are mathematical values, so a zero is +0.
PrJsValue nullableNumber(double value) {
    if (prF64IsNan(value))
        return prJsNull();
    return prJsNumber(value == 0 ? 0 : value);
}

// A double (webidl/#js-double), which is finite.
bool readFiniteNumber(PrJsRealm* realm, PrJsValue value, double* out) {
    if (!prJsValueToNumber(realm, value, out))
        return false;
    return prF64IsFinite(*out) || typeError(realm, "The provided double value is non-finite");
}

// A nullable double (webidl/#js-nullable-type): null and undefined are NaN, and any other value converts to a finite
// double.
bool readNullableNumber(PrJsRealm* realm, PrJsValue value, double* out) {
    if (prJsValueIsNull(value) || prJsValueIsUndefined(value)) {
        *out = kPrF64Nan;
        return true;
    }
    return readFiniteNumber(realm, value, out);
}

// A CSSNumberish? time (web-animations-2/#the-animation-interface): null for NaN, a percentage of a progress-based
// timeline as a CSSUnitValue, and milliseconds as a double.
PrJsValue numberish(PrJsRealm* realm, double time, bool percent) {
    if (prF64IsNan(time) || !percent)
        return nullableNumber(time);
    return cssJsUnitValue(realm, time == 0 ? 0 : time, PrCssUnit_Percent);
}

// Reads a CSSNumberish? time, as a time of an animation on a progress-based timeline if `progress`
// (web-animations-2/#validate-a-cssnumberish-time): null and undefined are NaN, a time on a progress-based timeline is
// a CSSNumericValue of percentages, and any other is milliseconds, which a CSSNumericValue gives in a unit of duration.
// Throws a TypeError for any other.
bool readNumberish(PrCssJs* binding, PrJsValue value, bool progress, double* out) {
    PrJsRealm* realm = binding->realm;
    if (prJsValueIsNull(value) || prJsValueIsUndefined(value)) {
        *out = kPrF64Nan;
        return true;
    }
    if (!cssJsIsNumeric(value))
        return progress ? typeError(realm, "The time must be a percentage") : readFiniteNumber(realm, value, out);
    if (cssJsNumericTo(binding, value, progress ? PrCssUnit_Percent : PrCssUnit_Ms, out))
        return true;
    if (prJsExceptionPending(binding->heap))
        return false;
    return typeError(realm, progress ? "The time must be a percentage" : "The time must be a duration");
}

// Reads `text` as an offset: a number or a percentage, or a calc() that simplifies to one, which is finite. Returns
// false if it is not one.
bool readFraction(PrStringView text, double* out) {
    PrCssValue* parsed = prCssValueCreate();
    bool found = false;
    if (prCssValueParseNumeric(text, parsed) == PrStatus_Ok) {
        // A calc() simplifies to one sum of its terms, which is an offset if its only term is a number or a percentage.
        uint32_t terms = 0;
        for (uint32_t node = 0; node < prCssValueSize(parsed); ++node) {
            PrCssValueFields fields = prCssValueFields(parsed, node);
            if (fields.kind == PrCssValueKind_Math)
                continue;
            ++terms;
            bool number = fields.kind == PrCssValueKind_Number || fields.kind == PrCssValueKind_Integer;
            bool percent = fields.kind == PrCssValueKind_Percentage;
            found = number || percent;
            *out = percent ? fields.number.value / 100 : fields.number.value;
        }
        found = found && terms == 1 && prF64IsFinite(*out);
    }
    prCssValueDestroy(parsed);
    return found;
}

// A keyframe's offset: a fraction of the iteration, NaN for none, or a timeline offset, its range and percentage.
struct ReadOffset {
    double offset;
    PrCssKeyword range;             // PrCssKeyword_Normal for none
    double rangeOffset;
};

// A keyframe's offset (web-animations-2/#keyframe-offset-type): null and undefined are none, a string or a
// CSSNumericValue is CSS text, a number or a percentage, or a calc() that simplifies to one, or a timeline offset,
// which a TimelineRangeOffset gives too, and any other value converts to a finite double. Throws a TypeError for text
// that is neither.
bool readOffset(PrJsRealm* realm, PrJsValue value, ReadOffset* out) {
    *out = ReadOffset{.offset = kPrF64Nan, .range = PrCssKeyword_Normal, .rangeOffset = 0};
    PrJsObject* object = prJsValueObject(value);
    if (!prJsValueIsString(value) && object == nullptr)
        return readNullableNumber(realm, value, &out->offset);
    PrTextBuffer timeline = {};
    bool ok = true;
    if (object != nullptr && !cssJsIsNumeric(value)) {
        // A TimelineRangeOffset: its range name, which it must give, and its offset, which is 0% if not given.
        PrJsValue rangeName = prJsUndefined();
        PrJsValue offset = prJsUndefined();
        PrStringView read = {};
        ok = prJsValueProperty(realm, value, "rangeName", &rangeName) && prJsValueProperty(realm, value, "offset", &offset);
        if (ok && (prJsValueIsUndefined(rangeName) || prJsValueIsNull(rangeName)))
            ok = typeError(realm, "Invalid keyframe offset");
        if (ok && prJsValueToString(realm, rangeName, &read)) {
            prTextBufferAppend(&timeline, read);
            prTextBufferAppendChar(&timeline, ' ');
            if (prJsValueIsUndefined(offset))
                prTextBufferAppend(&timeline, "0%");
            else if (prJsValueToString(realm, offset, &read))
                prTextBufferAppend(&timeline, read);
            else
                ok = false;
        } else {
            ok = false;
        }
    } else {
        PrStringView text = {};
        ok = prJsValueToString(realm, value, &text);
        if (ok && !readFraction(text, &out->offset))
            prTextBufferAppend(&timeline, text);
    }
    if (ok && timeline.size != 0 &&
            !prCssTimelineOffsetParse(prTextBufferView(&timeline), &out->range, &out->rangeOffset))
        ok = typeError(realm, "Invalid keyframe offset");
    prTextBufferReset(&timeline);
    return ok;
}

// A member of an enumeration, of the first `count` of `values`, which throws a TypeError for a string that is not one.
bool readEnum(PrJsRealm* realm, PrJsValue value, const PrStringView* values, uint32_t count, uint32_t* out) {
    PrStringView given = {};
    if (!prJsValueToString(realm, value, &given))
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        if (given == values[i]) {
            *out = i;
            return true;
        }
    }
    return typeError(realm, "The provided value is not a valid enum value");
}

// The enumerations, by PrCssFillMode, PrCssPlaybackDirection, PrCssComposite, PrCssPlayState and PrCssReplaceState.
// CompositeOperation is the first three composites, and CompositeOperationOrAuto all four.
constexpr PrStringView kFills[] = {"none", "forwards", "backwards", "both", "auto"};
constexpr PrStringView kDirections[] = {"normal", "reverse", "alternate", "alternate-reverse"};
constexpr PrStringView kComposites[] = {"replace", "add", "accumulate", "auto"};
constexpr PrStringView kPlayStates[] = {"idle", "running", "paused", "finished"};
constexpr PrStringView kReplaceStates[] = {"active", "removed", "persisted"};

// A dictionary's member, which is undefined where the dictionary is not an object.
bool member(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrJsValue* out) {
    *out = prJsUndefined();
    return prJsValueObject(dictionary) == nullptr || prJsValueProperty(realm, dictionary, name, out);
}

// An EffectTiming or an OptionalEffectTiming (web-animations-1/#the-effecttiming-dictionaries), whose members are read
// in lexicographic order. `members` gets the members that were given. The easing's text lives in the current scope.
bool readTiming(PrJsRealm* realm, PrJsValue dictionary, PrCssEffectTiming* out, PrCssTimingMembers* members) {
    *members = 0;
    if (prJsValueIsUndefined(dictionary) || prJsValueIsNull(dictionary))
        return true;
    if (prJsValueObject(dictionary) == nullptr)
        return typeError(realm, "The timing is not a dictionary");
    PrJsValue value = prJsUndefined();
    uint32_t index = 0;
    if (!member(realm, dictionary, "delay", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        if (!readFiniteNumber(realm, value, &out->delay))
            return false;
        *members |= PrCssTimingMember_Delay;
    }
    if (!member(realm, dictionary, "direction", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        if (!readEnum(realm, value, kDirections, countOf(kDirections), &index))
            return false;
        out->direction = PrCssPlaybackDirection(index);
        *members |= PrCssTimingMember_Direction;
    }
    if (!member(realm, dictionary, "duration", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        // (unrestricted double or DOMString): a number, or the string auto.
        if (prJsValueIsNumber(value)) {
            out->duration = prJsValueNumber(value);
            if (prF64IsNan(out->duration))
                return typeError(realm, "The duration is NaN");
        } else {
            PrStringView duration = {};
            if (!prJsValueToString(realm, value, &duration))
                return false;
            if (duration != "auto")
                return typeError(realm, "The duration is not a number or auto");
            out->duration = kPrF64Nan;
        }
        *members |= PrCssTimingMember_Duration;
    }
    if (!member(realm, dictionary, "easing", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        if (!prJsValueToString(realm, value, &out->easing))
            return false;
        *members |= PrCssTimingMember_Easing;
    }
    if (!member(realm, dictionary, "endDelay", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        if (!readFiniteNumber(realm, value, &out->endDelay))
            return false;
        *members |= PrCssTimingMember_EndDelay;
    }
    if (!member(realm, dictionary, "fill", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        if (!readEnum(realm, value, kFills, countOf(kFills), &index))
            return false;
        out->fill = PrCssFillMode(index);
        *members |= PrCssTimingMember_Fill;
    }
    if (!member(realm, dictionary, "iterationStart", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        if (!readFiniteNumber(realm, value, &out->iterationStart))
            return false;
        *members |= PrCssTimingMember_IterationStart;
    }
    if (!member(realm, dictionary, "iterations", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        if (!prJsValueToNumber(realm, value, &out->iterations))
            return false;
        *members |= PrCssTimingMember_Iterations;
    }
    return true;
}

// Throws the TypeError of a refused timing or keyframes, the SyntaxError of a refused pseudo-element, or the
// InvalidStateError of a refused control.
bool throwStatus(PrJsRealm* realm, PrStatus status) {
    if (status == PrStatus_Syntax)
        return prWebIdlJsThrow(realm, "SyntaxError", "The pseudo-element is not one that an animation targets");
    if (status == PrStatus_InvalidState)
        return prWebIdlJsThrow(realm, "InvalidStateError", "The animation is not in a state that allows this");
    return typeError(realm, "The value is not one that the animation accepts");
}

// ---------------------------------------------------------------------------------------------------------------------
// Keyframes (web-animations-1/#processing-a-keyframes-argument)

// Writes the CSS name of the IDL name of an animation property to `out`
// (web-animations-1/#idl-attribute-name-to-animation-property-name). Returns false for a name that is not one: a name
// with a dash other than a custom property's, and float and offset, which are spelled cssFloat and cssOffset.
bool animationPropertyName(PrStringView name, PrTextBuffer* out) {
    prTextBufferClear(out);
    if (name.size >= 2 && name.data[0] == '-' && name.data[1] == '-') {
        prTextBufferAppend(out, name);
        return true;
    }
    if (name == "cssFloat" || name == "cssOffset") {
        prTextBufferAppend(out, name == "cssFloat" ? "float" : "offset");
        return true;
    }
    if (name == "float" || name == "offset")
        return false;
    for (size_t i = 0; i < name.size; ++i) {
        char c = name.data[i];
        if (c == '-')
            return false;
        if (prAsciiIsUpper(c)) {
            prTextBufferAppendChar(out, '-');
            prTextBufferAppendChar(out, prAsciiLower(c));
        } else {
            prTextBufferAppendChar(out, c);
        }
    }
    return true;
}

// The IDL name of a property's CSS name (web-animations-1/#animation-property-name-to-idl-attribute-name).
PrRawString idlPropertyName(PrStringView name) {
    if (name.size >= 2 && name.data[0] == '-' && name.data[1] == '-')
        return prRawStringCopy(name);
    if (name == "float" || name == "offset")
        return prRawStringCopy(name == "float" ? "cssFloat" : "cssOffset");
    PrTextBuffer idl = {};
    bool upper = false;
    for (size_t i = 0; i < name.size; ++i) {
        char c = name.data[i];
        if (c == '-') {
            upper = idl.size != 0;
            continue;
        }
        prTextBufferAppendChar(&idl, upper ? prAsciiUpper(c) : c);
        upper = false;
    }
    PrRawString out = prRawStringCopy(prTextBufferView(&idl));
    prTextBufferReset(&idl);
    return out;
}

// A property of a keyframe object: its IDL name, which lives in the current scope, and its CSS name.
struct AnimationProperty {
    PrStringView idl;
    PrRawString css;
};

// A property of a keyframe as it is read: its CSS name, which `ReadKeyframes` owns, and its value, which lives in the
// current scope.
struct ReadProperty {
    PrRawString name;
    PrStringView value;
};

// A keyframe as it is read, whose properties are `count` properties of its keyframes from `first`. Its easing lives in
// the current scope.
struct ReadKeyframe {
    double offset;
    PrCssKeyword range;
    double rangeOffset;
    double computedOffset;
    PrStringView easing;
    PrCssComposite composite;
    uint32_t first;
    uint32_t count;
};

// A keyframes argument as it is read, and the form of it that the C interface takes, which refers to it.
struct ReadKeyframes {
    PrJsRealm* realm;
    RawArray<ReadKeyframe> frames;
    RawArray<ReadProperty> properties;
    RawArray<PrCssKeyframe> keyframes;
    RawArray<PrCssKeyframeProperty> views;

    ReadKeyframe& add(double computedOffset) {
        ReadKeyframe& frame = frames.emplace();
        frame = {
            .offset = kPrF64Nan,
            .range = PrCssKeyword_Normal,
            .rangeOffset = 0,
            .computedOffset = computedOffset,
            .easing = "linear",
            .composite = PrCssComposite_Auto,
            .first = properties.count,
            .count = 0,
        };
        return frame;
    }

    // Adds a property to the last keyframe, which takes the name.
    void addProperty(PrRawString name, PrStringView value) {
        properties.push({.name = name, .value = value});
        ++frames.data[frames.count - 1].count;
    }

    // The C form of the keyframes.
    const PrCssKeyframe* PR_NULLABLE build() {
        views.clear();
        keyframes.clear();
        for (uint32_t i = 0; i < properties.count; ++i)
            views.push({.name = prRawStringView(&properties.data[i].name), .value = properties.data[i].value});
        for (uint32_t i = 0; i < frames.count; ++i) {
            const ReadKeyframe& frame = frames.data[i];
            keyframes.push({
                .offset = frame.offset,
                .computedOffset = frame.computedOffset,
                .range = frame.range,
                .rangeOffset = frame.rangeOffset,
                .easing = frame.easing,
                .composite = frame.composite,
                .properties = views.data + frame.first,
                .propertyCount = frame.count,
            });
        }
        return keyframes.data;
    }

    void reset() {
        for (uint32_t i = 0; i < properties.count; ++i)
            prRawStringReset(&properties.data[i].name);
        frames.reset();
        properties.reset();
        keyframes.reset();
        views.reset();
    }
};

void resetProperties(RawArray<AnimationProperty>* properties) {
    for (uint32_t i = 0; i < properties->count; ++i)
        prRawStringReset(&properties->data[i].css);
    properties->reset();
}

// The animation properties of an object: its own enumerable string keys that name an animatable property, a shorthand
// of one, or a custom property, in code point order of their IDL names.
bool animationProperties(PrJsRealm* realm, PrJsValue object, RawArray<AnimationProperty>* out) {
    struct Collect {
        RawArray<AnimationProperty>* out;
        PrTextBuffer css;
    };
    Collect collect = {.out = out, .css = {}};
    auto key = [](void* PR_NULLABLE data, PrStringView name) {
        Collect* at = static_cast<Collect*>(data);
        if (animationPropertyName(name, &at->css) && prCssPropertyAnimatable(prTextBufferView(&at->css)))
            at->out->push({.idl = name, .css = prRawStringCopy(prTextBufferView(&at->css))});
        return true;
    };
    bool ok = prJsValueOwnKeys(realm, object, key, &collect);
    prTextBufferReset(&collect.css);
    sortItems(out->span(), [](const AnimationProperty& x, const AnimationProperty& y) {
        return prStringCompare(x.idl, y.idl) < 0;
    });
    return ok;
}

// The composite, easing and offset of a BaseKeyframe, in that order.
bool readBaseKeyframe(PrJsRealm* realm, PrJsValue object, ReadKeyframe* out) {
    PrJsValue value = prJsUndefined();
    uint32_t composite = 0;
    if (!prJsValueProperty(realm, object, "composite", &value))
        return false;
    if (!prJsValueIsUndefined(value)) {
        if (!readEnum(realm, value, kComposites, countOf(kComposites), &composite))
            return false;
        out->composite = PrCssComposite(composite);
    }
    if (!prJsValueProperty(realm, object, "easing", &value) ||
            (!prJsValueIsUndefined(value) && !prJsValueToString(realm, value, &out->easing)))
        return false;
    ReadOffset offset = {};
    if (!prJsValueProperty(realm, object, "offset", &value) || !readOffset(realm, value, &offset))
        return false;
    out->offset = offset.offset;
    out->range = offset.range;
    out->rangeOffset = offset.rangeOffset;
    return true;
}

// The values that a sequence gives, as strings, with the realm that converts them.
struct Strings {
    PrJsRealm* realm;
    RawArray<PrStringView> values;
};

bool pushString(void* PR_NULLABLE data, PrJsValue value) {
    Strings* at = static_cast<Strings*>(data);
    PrStringView item = {};
    if (!prJsValueToString(at->realm, value, &item))
        return false;
    at->values.push(item);
    return true;
}

// A property's values, a DOMString, or a sequence<DOMString> where `lists` allows one, appended to `out`.
bool readPropertyValues(PrJsRealm* realm, PrJsValue value, bool lists, Strings* out) {
    if (lists && prJsValueObject(value) != nullptr) {
        PrJsValue method = prJsUndefined();
        if (!prJsValueMethod(realm, value, PrJsWellKnownSymbol_Iterator, &method))
            return false;
        if (!prJsValueIsUndefined(method))
            return prJsValueIterate(realm, value, method, pushString, out);
    }
    return pushString(out, value);
}

// A member of BasePropertyIndexedKeyframe, offset, easing or composite, which is a sequence or a single value, of which
// `read` reads each item.
bool readIndexedMember(PrJsRealm* realm, PrJsValue object, PrStringView name,
        bool (*read)(void* PR_NULLABLE context, PrJsValue value), void* context) {
    PrJsValue value = prJsUndefined();
    PrJsValue method = prJsUndefined();
    if (!prJsValueProperty(realm, object, name, &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    if (prJsValueObject(value) != nullptr && !prJsValueMethod(realm, value, PrJsWellKnownSymbol_Iterator, &method))
        return false;
    if (!prJsValueIsUndefined(method))
        return prJsValueIterate(realm, value, method, read, context);
    return read(context, value);
}

// The keyframes of the list form, in which each item is a keyframe.
bool readKeyframeList(PrJsRealm* realm, PrJsValue input, PrJsValue method, ReadKeyframes* out) {
    auto item = [](void* PR_NULLABLE data, PrJsValue frameValue) {
        ReadKeyframes* read = static_cast<ReadKeyframes*>(data);
        PrJsRealm* realm = read->realm;
        if (prJsValueObject(frameValue) == nullptr && !prJsValueIsNull(frameValue) && !prJsValueIsUndefined(frameValue))
            return typeError(realm, "A keyframe is not an object");
        read->add(kPrF64Nan);
        if (prJsValueObject(frameValue) == nullptr)
            return true;
        RawArray<AnimationProperty> properties = {};
        // The keyframe's BaseKeyframe members convert before its own properties are listed
        // (web-animations-1/#process-a-keyframe-like-object).
        bool ok = readBaseKeyframe(realm, frameValue, &read->frames.data[read->frames.count - 1]) &&
            animationProperties(realm, frameValue, &properties);
        for (uint32_t i = 0; ok && i < properties.count; ++i) {
            PrJsValue value = prJsUndefined();
            Strings values = {.realm = realm, .values = {}};
            ok = prJsValueProperty(realm, frameValue, properties.data[i].idl, &value) &&
                readPropertyValues(realm, value, false, &values);
            if (ok) {
                read->addProperty(properties.data[i].css, values.values.data[0]);
                properties.data[i].css = prRawStringNull();
            }
            values.values.reset();
        }
        resetProperties(&properties);
        return ok;
    };
    return prJsValueIterate(realm, input, method, item, out);
}

// The members of the property-indexed form that apply to its keyframes in order.
struct IndexedMembers {
    PrJsRealm* realm;
    RawArray<ReadOffset> offsets;
    RawArray<PrStringView> easings;
    RawArray<PrCssComposite> composites;
};

bool readIndexedComposite(void* PR_NULLABLE data, PrJsValue value) {
    IndexedMembers* at = static_cast<IndexedMembers*>(data);
    uint32_t composite = 0;
    if (!readEnum(at->realm, value, kComposites, countOf(kComposites), &composite))
        return false;
    at->composites.push(PrCssComposite(composite));
    return true;
}

bool readIndexedEasing(void* PR_NULLABLE data, PrJsValue value) {
    IndexedMembers* at = static_cast<IndexedMembers*>(data);
    PrStringView easing = {};
    if (!prJsValueToString(at->realm, value, &easing))
        return false;
    at->easings.push(easing);
    return true;
}

bool readIndexedOffset(void* PR_NULLABLE data, PrJsValue value) {
    IndexedMembers* at = static_cast<IndexedMembers*>(data);
    ReadOffset offset = {};
    if (!readOffset(at->realm, value, &offset))
        return false;
    at->offsets.push(offset);
    return true;
}

// The keyframes of the property-indexed form: each property's values are spaced evenly, and the keyframes at equal
// offsets merge. The offsets apply to the keyframes in order, and an easing list or a composite list repeats over them.
bool readIndexedKeyframes(PrJsRealm* realm, PrJsValue input, ReadKeyframes* out) {
    IndexedMembers members = {.realm = realm, .offsets = {}, .easings = {}, .composites = {}};
    bool ok = readIndexedMember(realm, input, "composite", readIndexedComposite, &members) &&
        readIndexedMember(realm, input, "easing", readIndexedEasing, &members) &&
        readIndexedMember(realm, input, "offset", readIndexedOffset, &members);
    // A value of a property at the offset that its position among the property's values spaces it at.
    struct IndexedValue {
        double offset;
        uint32_t property;
        PrStringView value;
    };
    RawArray<AnimationProperty> properties = {};
    RawArray<IndexedValue> values = {};
    ok = ok && animationProperties(realm, input, &properties);
    for (uint32_t i = 0; ok && i < properties.count; ++i) {
        PrJsValue value = prJsUndefined();
        Strings list = {.realm = realm, .values = {}};
        ok = prJsValueProperty(realm, input, properties.data[i].idl, &value) && readPropertyValues(realm, value, true, &list);
        for (uint32_t k = 0; ok && k < list.values.count; ++k) {
            double offset = list.values.count == 1 ? 1 : double(k) / double(list.values.count - 1);
            values.push({.offset = offset, .property = i, .value = list.values.data[k]});
        }
        list.values.reset();
    }
    stableSortItems(values.span(), [](const IndexedValue& x, const IndexedValue& y) { return x.offset < y.offset; });
    for (uint32_t i = 0; ok && i < values.count; ++i) {
        const IndexedValue& value = values.data[i];
        if (out->frames.count == 0 || out->frames.data[out->frames.count - 1].computedOffset != value.offset)
            out->add(value.offset);
        out->addProperty(prRawStringClone(&properties.data[value.property].css), value.value);
    }
    values.reset();
    resetProperties(&properties);
    for (uint32_t i = 0; ok && i < members.offsets.count; ++i) {
        const ReadOffset& given = members.offsets.data[i];
        double offset = given.offset;
        if (i < out->frames.count) {
            ReadKeyframe& frame = out->frames.data[i];
            frame.offset = offset;
            frame.range = given.range;
            frame.rangeOffset = given.rangeOffset;
            if (!prF64IsNan(offset))
                frame.computedOffset = offset;
        } else if (!prF64IsNan(offset) && !(offset >= 0 && offset <= 1)) {
            // An offset past the keyframes is still checked.
            ok = typeError(realm, "An offset is outside [0, 1]");
        }
    }
    for (uint32_t i = 0; ok && members.easings.count != 0 && i < out->frames.count; ++i)
        out->frames.data[i].easing = members.easings.data[i % members.easings.count];
    for (uint32_t i = 0; ok && members.composites.count != 0 && i < out->frames.count; ++i)
        out->frames.data[i].composite = members.composites.data[i % members.composites.count];
    // An easing that does not parse throws even where no keyframe would use it.
    for (uint32_t i = 0; ok && i < members.easings.count; ++i) {
        if (!prCssEasingValid(members.easings.data[i]))
            ok = typeError(realm, "An easing is not an <easing-function>");
    }
    members.offsets.reset();
    members.easings.reset();
    members.composites.reset();
    return ok;
}

// Processes a keyframes argument into `out` (web-animations-1/#processing-a-keyframes-argument).
bool readKeyframes(PrJsRealm* realm, PrJsValue input, ReadKeyframes* out) {
    if (prJsValueIsNull(input) || prJsValueIsUndefined(input))
        return true;
    if (prJsValueObject(input) == nullptr)
        return typeError(realm, "The keyframes are not an object");
    PrJsValue method = prJsUndefined();
    if (!prJsValueMethod(realm, input, PrJsWellKnownSymbol_Iterator, &method))
        return false;
    if (!prJsValueIsUndefined(method))
        return readKeyframeList(realm, input, method, out);
    return readIndexedKeyframes(realm, input, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes and lifetimes

PrCssTimeline* timelineOf(void* handle) {
    return static_cast<PrCssTimeline*>(handle);
}

// A timeline lives by its document's tree.
PrJsOpaqueRoot timelineRoot(void* handle) {
    PrDomDocument* document = prCssTimelineDocument(timelineOf(handle));
    if (document == nullptr)
        return {.identity = handle, .kind = nullptr};
    return prDomJsNodeRoot(prDomDocumentAsNode(document));
}

constexpr PrJsHostClass kTimelineClass = {
    .name = "AnimationTimeline",
    .retainFn = [](void* handle) { prCssTimelineRetain(timelineOf(handle)); },
    .releaseFn = [](void* handle) { prCssTimelineRelease(timelineOf(handle)); },
    .rootFn = timelineRoot,
};

constexpr PrJsHostClass kDocumentTimelineClass = {
    .name = "DocumentTimeline",
    .parent = &kTimelineClass,
    .retainFn = kTimelineClass.retainFn,
    .releaseFn = kTimelineClass.releaseFn,
    .rootFn = timelineRoot,
};

constexpr PrJsHostClass kScrollTimelineClass = {
    .name = "ScrollTimeline",
    .parent = &kTimelineClass,
    .retainFn = kTimelineClass.retainFn,
    .releaseFn = kTimelineClass.releaseFn,
    .rootFn = timelineRoot,
};

constexpr PrJsHostClass kViewTimelineClass = {
    .name = "ViewTimeline",
    .parent = &kScrollTimelineClass,
    .retainFn = kTimelineClass.retainFn,
    .releaseFn = kTimelineClass.releaseFn,
    .rootFn = timelineRoot,
};

// The class of a timeline's wrappers, by its kind.
const PrJsHostClass* timelineClassOf(const PrCssTimeline* timeline) {
    switch (prCssTimelineKind(timeline)) {
        case PrCssTimelineKind_Scroll: return &kScrollTimelineClass;
        case PrCssTimelineKind_View: return &kViewTimelineClass;
        default: return &kDocumentTimelineClass;
    }
}

PrCssKeyframeEffect* effectOf(void* handle) {
    return static_cast<PrCssKeyframeEffect*>(handle);
}

constexpr PrJsHostClass kEffectClass = {
    .name = "AnimationEffect",
    .retainFn = [](void* handle) { prCssKeyframeEffectRetain(effectOf(handle)); },
    .releaseFn = [](void* handle) { prCssKeyframeEffectRelease(effectOf(handle)); },
};

constexpr PrJsHostClass kKeyframeEffectClass = {
    .name = "KeyframeEffect",
    .parent = &kEffectClass,
    .retainFn = kEffectClass.retainFn,
    .releaseFn = kEffectClass.releaseFn,
};

PrJsValue timelineValue(PrJsRealm* realm, PrCssTimeline* PR_NULLABLE timeline) {
    if (timeline == nullptr)
        return prJsNull();
    return prJsObjectValue(prJsWrap(realm, timelineClassOf(timeline), timeline));
}

PrJsValue effectValue(PrJsRealm* realm, PrCssKeyframeEffect* PR_NULLABLE effect) {
    if (effect == nullptr)
        return prJsNull();
    return prJsObjectValue(prJsWrap(realm, &kKeyframeEffectClass, effect));
}

PrCssAnimation* animationOf(void* handle) {
    PrCssAnimation* animation = prCssAnimationFromEventTarget(static_cast<PrDomEventTarget*>(handle));
    PR_ASSERT(animation != nullptr);
    return animation;
}

// The animation's wrapper keeps alive its effect and its timeline, which script gets back from it, along with the event
// target's callbacks.
void animationTrace(void* handle, PrJsTracer* tracer) {
    prDomJsTargetTrace(handle, tracer);
    PrCssAnimation* animation = animationOf(handle);
    if (PrCssKeyframeEffect* effect = prCssAnimationEffect(animation))
        prJsTracerVisitHandle(tracer, &kKeyframeEffectClass, effect);
    if (PrCssTimeline* timeline = prCssAnimationTimeline(animation))
        prJsTracerVisitHandle(tracer, timelineClassOf(timeline), timeline);
}

// The classes of animations and of their events, whose wrappers the DOM's binding makes, which asks the binding for
// their class. An animation's class is the DOM's EventTarget class, whose wrapper also keeps its effect and timeline.
constexpr PrJsHostClass kAnimationClass = [] {
    PrJsHostClass animation = jsDerivedClass(kDomJsEventTargetClass, &kDomJsEventTargetClass, "Animation");
    animation.traceFn = animationTrace;
    return animation;
}();
constexpr PrJsHostClass kCssAnimationClass = jsDerivedClass(kAnimationClass, &kAnimationClass, "CSSAnimation");
constexpr PrJsHostClass kCssTransitionClass = jsDerivedClass(kAnimationClass, &kAnimationClass, "CSSTransition");
constexpr PrJsHostClass kPlaybackEventClass =
    jsDerivedClass(kDomJsEventClass, &kDomJsEventClass, "AnimationPlaybackEvent");
constexpr PrJsHostClass kTransitionEventClass = jsDerivedClass(kDomJsEventClass, &kDomJsEventClass, "TransitionEvent");
constexpr PrJsHostClass kAnimationEventClass = jsDerivedClass(kDomJsEventClass, &kDomJsEventClass, "AnimationEvent");

// The wrapper of an animation, or null.
PrJsValue animationValue(PrCssJs* binding, PrCssAnimation* PR_NULLABLE animation) {
    if (animation == nullptr)
        return prJsNull();
    return prJsObjectValue(prDomJsWrap(binding->dom, prCssAnimationAsEventTarget(animation)));
}

PrCssAnimation* PR_NULLABLE thisAnimation(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kAnimationClass);
    return handle != nullptr ? animationOf(handle) : nullptr;
}

// An animation's wrapper is an Animation, a CSSAnimation or a CSSTransition.
const PrJsHostClass* PR_NULLABLE animationClassOf(void* PR_NULLABLE, PrDomEventTarget* target, const PrJsHostClass* base) {
    (void)base;
    PrCssAnimation* animation = prCssAnimationFromEventTarget(target);
    if (animation == nullptr)
        return nullptr;
    switch (prCssAnimationKind(animation)) {
        case PrCssAnimationKind_Css:
            return &kCssAnimationClass;
        case PrCssAnimationKind_Transition:
            return &kCssTransitionClass;
        default:
            return &kAnimationClass;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The promises of an animation, and the document's notifications

// The internal values of an animation's wrapper: each promise that it holds, and the generation that the promise stands
// for, from the promise's base (PrCssAnimationPromise times two).
constexpr uint32_t kInternalPromise = 0;
constexpr uint32_t kInternalGeneration = 1;

uint32_t promiseBase(PrCssAnimationPromise which) {
    return uint32_t(which) * 2;
}

// Settles the wrapper's promise with the animation, or rejects it with an AbortError, which reports no unhandled
// rejection (web-animations-1/#animation-reset-an-animations-pending-tasks, web-animations-1/#cancel-an-animation).
void settlePromise(PrJsRealm* realm, PrJsObject* wrapper, PrCssAnimationPromise which, PrCssPromiseState state) {
    PrJsObject* promise = prJsValueObject(prJsWrapperInternal(wrapper, promiseBase(which) + kInternalPromise));
    if (state == PrCssPromiseState_Fulfilled) {
        prJsPromiseResolve(realm, promise, prJsObjectValue(wrapper));
    } else if (state == PrCssPromiseState_Rejected) {
        prJsPromiseMarkHandled(promise);
        prJsPromiseReject(realm, promise, prWebIdlJsDomException(realm, "AbortError", "The animation was aborted"));
    }
}

// The wrapper's current promise, made for the animation's current generation in its state.
PrJsValue promiseOf(PrJsObject* wrapper, PrCssAnimation* animation, PrCssAnimationPromise which) {
    PrJsRealm* realm = prJsWrapperRealm(wrapper);
    PR_ASSERT(realm != nullptr);
    uint32_t generation = 0;
    PrCssPromiseState state = prCssAnimationPromiseState(animation, which, &generation);
    uint32_t base = promiseBase(which);
    PrJsValue held = prJsWrapperInternal(wrapper, base + kInternalPromise);
    PrJsValue heldGeneration = prJsWrapperInternal(wrapper, base + kInternalGeneration);
    if (!prJsValueIsUndefined(held) && prJsValueNumber(heldGeneration) == double(generation))
        return held;
    PrJsValue promise = prJsObjectValue(prJsObjectCreatePromise(realm));
    prJsWrapperSetInternal(wrapper, base + kInternalPromise, promise);
    prJsWrapperSetInternal(wrapper, base + kInternalGeneration, prJsNumber(generation));
    settlePromise(realm, wrapper, which, state);
    return promise;
}

// A promise that settles settles the wrapper's, in the wrapper's realm, if the wrapper holds the promise of that
// generation. An animation without a wrapper holds none.
void promiseSettled(void* PR_NULLABLE context, PrCssAnimation* animation, PrCssAnimationPromise which,
        uint32_t generation, PrCssPromiseState state) {
    PrJsHeap* heap = cssJsLinkHeap(context);
    PrJsObject* wrapper = heap != nullptr ? prDomJsTargetWrapper(prCssAnimationAsEventTarget(animation)) : nullptr;
    if (wrapper == nullptr)
        return;
    uint32_t scope = prJsScopeBegin(heap);
    prJsScopeKeep(heap, prJsObjectValue(wrapper));
    PrJsValue heldGeneration = prJsWrapperInternal(wrapper, promiseBase(which) + kInternalGeneration);
    if (!prJsValueIsUndefined(heldGeneration) && prJsValueNumber(heldGeneration) == double(generation))
        settlePromise(prJsWrapperRealm(wrapper), wrapper, which, state);
    prJsScopeEnd(heap, scope);
}

// The finish notification steps run in a microtask of the animation's wrapper's realm, which holds the animation. An
// animation without a wrapper has nothing that script hears, so its steps run at once.
void scheduleFinish(void* PR_NULLABLE context, PrCssAnimation* animation) {
    PrJsHeap* heap = cssJsLinkHeap(context);
    PrJsObject* wrapper = heap != nullptr ? prDomJsTargetWrapper(prCssAnimationAsEventTarget(animation)) : nullptr;
    if (wrapper == nullptr) {
        prCssAnimationNotifyFinished(animation);
        return;
    }
    prCssAnimationRetain(animation);
    auto notify = [](void* PR_NULLABLE data) {
        PrCssAnimation* animation = static_cast<PrCssAnimation*>(data);
        prCssAnimationNotifyFinished(animation);
        prCssAnimationRelease(animation);
    };
    auto dropped = [](void* PR_NULLABLE data) { prCssAnimationRelease(static_cast<PrCssAnimation*>(data)); };
    prJsRealmEnqueueJob(prJsWrapperRealm(wrapper), notify, dropped, animation);
}

// Makes the notifications about the animations of `document` reach the wrappers of the binding's heap.
void observeAnimations(PrCssJs* binding, PrDomDocument* document) {
    const PrCssAnimationCallback callback = {
        .context = cssJsLinkRetain(binding),
        .promiseSettled = promiseSettled,
        .scheduleFinish = scheduleFinish,
        .releaseFn = cssJsLinkRelease,
    };
    prCssDocumentSetAnimationCallback(document, &callback);
}

// Observes the animations of the timeline's document, which runs the animations that follow the timeline, whichever
// document's script made them (web-animations-1/#animation-document-for-timing).
void observeTimeline(PrCssJs* binding, const PrCssTimeline* PR_NULLABLE timeline) {
    PrDomDocument* document = timeline != nullptr ? prCssTimelineDocument(timeline) : nullptr;
    if (document != nullptr)
        observeAnimations(binding, document);
}

// The global's document, whose animations the binding then observes. Throws a TypeError if the global has none.
PrDomDocument* PR_NULLABLE globalDocument(PrCssJs* binding) {
    PrDomDocument* document = prDomJsGlobalDocument(binding->dom);
    if (document == nullptr) {
        typeError(binding->realm, "The global has no document");
        return nullptr;
    }
    observeAnimations(binding, document);
    return document;
}

// ---------------------------------------------------------------------------------------------------------------------
// AnimationTimeline and DocumentTimeline

PrCssTimeline* PR_NULLABLE thisTimeline(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kTimelineClass);
    return handle != nullptr ? timelineOf(handle) : nullptr;
}

bool isProgress(const PrCssTimeline* PR_NULLABLE timeline) {
    return timeline != nullptr && prCssTimelineKind(timeline) != PrCssTimelineKind_Document;
}

bool timelineCurrentTime(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssTimeline* timeline = thisTimeline(call);
    return timeline != nullptr &&
        prJsCallReturn(call, numberish(prJsCallRealm(call), prCssTimelineCurrentTime(timeline), isProgress(timeline)));
}

// duration (web-animations-2/#dom-animationtimeline-duration): 100% of a progress-based timeline, and none of a
// document timeline.
bool timelineDuration(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssTimeline* timeline = thisTimeline(call);
    return timeline != nullptr && prJsCallReturn(call, numberish(prJsCallRealm(call),
        isProgress(timeline) ? 100 : kPrF64Nan, true));
}

// The members of ScrollAxis (scroll-animations-1/#enumdef-scrollaxis), by PrCssScrollAxis.
constexpr PrStringView kAxes[] = {"block", "inline", "x", "y"};

// An element's wrapper, or null.
PrJsValue elementValue(PrCssJs* binding, PrDomElement* PR_NULLABLE element) {
    if (element == nullptr)
        return prJsNull();
    return prJsObjectValue(prDomJsWrap(binding->dom, prDomElementAsEventTarget(element)));
}

// An (Element or CSSPseudoElement)? target, of which null is no element.
bool readTarget(PrJsRealm* realm, PrJsValue value, PrDomElement* PR_NULLABLE* out) {
    *out = nullptr;
    if (prJsValueIsNull(value) || prJsValueIsUndefined(value))
        return true;
    PrDomNode* node = prDomJsNodeFromValue(value);
    *out = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
    return *out != nullptr || typeError(realm, "The target is not an Element");
}

// A ScrollAxis member of a dictionary, which is block if undefined.
bool readAxis(PrJsRealm* realm, PrJsValue options, PrCssScrollAxis* out) {
    PrJsValue value = prJsUndefined();
    *out = PrCssScrollAxis_Block;
    if (!member(realm, options, "axis", &value))
        return false;
    uint32_t axis = PrCssScrollAxis_Block;
    if (!prJsValueIsUndefined(value) && !readEnum(realm, value, kAxes, countOf(kAxes), &axis))
        return false;
    *out = PrCssScrollAxis(axis);
    return true;
}

// Checks that a constructor's options are a dictionary: undefined, null or an object.
bool readOptions(PrJsRealm* realm, PrJsValue options) {
    return prJsValueIsUndefined(options) || prJsValueIsNull(options) || prJsValueObject(options) != nullptr ||
        typeError(realm, "The options are not a dictionary");
}

// scroll-animations-1/#dom-scrolltimeline-scrolltimeline, whose ScrollTimelineOptions has axis and source, in that
// order. A source that is not given is the document's scrolling element, and one that is null leaves the timeline
// inactive.
bool scrollTimelineConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "ScrollTimeline's constructor must be called with new");
    PrJsValue options = prJsCallArg(call, 0);
    PrCssScrollAxis axis = PrCssScrollAxis_Block;
    PrJsValue given = prJsUndefined();
    PrDomElement* source = nullptr;
    if (!readOptions(realm, options) || !readAxis(realm, options, &axis) || !member(realm, options, "source", &given) ||
            !readTarget(realm, given, &source))
        return false;
    PrDomDocument* document = globalDocument(binding);
    if (document == nullptr)
        return false;
    if (prJsValueIsUndefined(given))
        source = prCssDocumentScrollingElement(document);
    PrCssTimeline* timeline = prCssTimelineCreateScroll(document, source, axis);
    PrJsValue wrapper = timelineValue(realm, timeline);
    prCssTimelineRelease(timeline);
    return prJsCallReturn(call, wrapper);
}

struct InsetText {
    PrJsRealm* realm;
    PrTextBuffer text;
    uint32_t count;
};

bool appendInset(void* PR_NULLABLE context, PrJsValue value) {
    InsetText* inset = static_cast<InsetText*>(context);
    PrStringView item = {};
    if (!prJsValueToString(inset->realm, value, &item))
        return false;
    if (inset->count++ != 0)
        prTextBufferAppendChar(&inset->text, ' ');
    prTextBufferAppend(&inset->text, item);
    return true;
}

// scroll-animations-1/#dom-viewtimeline-viewtimeline, whose ViewTimelineOptions has axis, inset and subject, in that
// order. The inset is CSS text, or a sequence of CSSNumericValues and CSSKeywordValues, which reads as their CSS text,
// of one item of view-timeline-inset. Throws a TypeError if it is not one.
bool viewTimelineConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "ViewTimeline's constructor must be called with new");
    PrJsValue options = prJsCallArg(call, 0);
    PrCssScrollAxis axis = PrCssScrollAxis_Block;
    PrJsValue inset = prJsUndefined();
    PrJsValue given = prJsUndefined();
    PrDomElement* subject = nullptr;
    if (!readOptions(realm, options) || !readAxis(realm, options, &axis) || !member(realm, options, "inset", &inset))
        return false;
    // The union of DOMString and a sequence takes an iterable object as the sequence, which must have one or two items,
    // and anything else as a string (webidl/#es-union).
    InsetText text = {.realm = realm, .text = {}, .count = 0};
    PrJsValue iterator = prJsUndefined();
    bool ok =
        prJsValueObject(inset) == nullptr || prJsValueMethod(realm, inset, PrJsWellKnownSymbol_Iterator, &iterator);
    if (ok && !prJsValueIsUndefined(iterator)) {
        ok = prJsValueIterate(realm, inset, iterator, appendInset, &text);
        if (ok && (text.count == 0 || text.count > 2))
            ok = typeError(realm, "The inset must have one or two values");
    } else if (ok && !prJsValueIsUndefined(inset)) {
        ok = appendInset(&text, inset);
    }
    ok = ok && member(realm, options, "subject", &given) && readTarget(realm, given, &subject);
    PrDomDocument* document = ok ? globalDocument(binding) : nullptr;
    PrCssTimeline* timeline = nullptr;
    if (document != nullptr &&
            prCssTimelineCreateView(document, subject, axis, prTextBufferView(&text.text), &timeline) != PrStatus_Ok)
        ok = typeError(realm, "The inset is not a valid inset");
    prTextBufferReset(&text.text);
    if (timeline == nullptr)
        return false;
    PrJsValue wrapper = timelineValue(realm, timeline);
    prCssTimelineRelease(timeline);
    return ok && prJsCallReturn(call, wrapper);
}

PrCssTimeline* PR_NULLABLE thisProgressTimeline(PrJsCall* call, const PrJsHostClass* hostClass) {
    void* handle = prJsCallThisHandle(call, hostClass);
    return handle != nullptr ? timelineOf(handle) : nullptr;
}

bool scrollTimelineSource(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssTimeline* timeline = thisProgressTimeline(call, &kScrollTimelineClass);
    return timeline != nullptr && prJsCallReturn(call, elementValue(bindingOf(context), prCssTimelineSource(timeline)));
}

bool scrollTimelineAxis(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssTimeline* timeline = thisProgressTimeline(call, &kScrollTimelineClass);
    return timeline != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), kAxes[prCssTimelineAxis(timeline)]));
}

bool viewTimelineSubject(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssTimeline* timeline = thisProgressTimeline(call, &kViewTimelineClass);
    return timeline != nullptr &&
        prJsCallReturn(call, elementValue(bindingOf(context), prCssTimelineSubject(timeline)));
}

// startOffset and endOffset (scroll-animations-1/#dom-viewtimeline-startoffset), in px, which are 0 while the timeline
// is inactive.
template <bool End>
bool viewTimelineOffset(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssTimeline* timeline = thisProgressTimeline(call, &kViewTimelineClass);
    if (timeline == nullptr)
        return false;
    double start = 0;
    double end = 0;
    if (!prCssTimelineViewOffsets(timeline, &start, &end)) {
        start = 0;
        end = 0;
    }
    double offset = End ? end : start;
    return prJsCallReturn(call, cssJsUnitValue(prJsCallRealm(call), offset == 0 ? 0 : offset, PrCssUnit_Px));
}

// web-animations-1/#dom-documenttimeline-documenttimeline, whose DocumentTimelineOptions has originTime.
bool documentTimelineConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "DocumentTimeline's constructor must be called with new");
    PrJsValue options = prJsCallArg(call, 0);
    PrJsValue origin = prJsUndefined();
    double originTime = 0;
    if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options) && prJsValueObject(options) == nullptr)
        return typeError(realm, "The options are not a dictionary");
    if (!member(realm, options, "originTime", &origin) ||
            (!prJsValueIsUndefined(origin) && !readFiniteNumber(realm, origin, &originTime)))
        return false;
    PrDomDocument* document = globalDocument(binding);
    if (document == nullptr)
        return false;
    PrCssTimeline* timeline = prCssTimelineCreate(document, originTime);
    PrJsValue wrapper = timelineValue(realm, timeline);
    prCssTimelineRelease(timeline);
    return prJsCallReturn(call, wrapper);
}

// ---------------------------------------------------------------------------------------------------------------------
// AnimationEffect and KeyframeEffect

PrCssKeyframeEffect* PR_NULLABLE thisEffect(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kEffectClass);
    return handle != nullptr ? effectOf(handle) : nullptr;
}

// A plain object's data property, as a dictionary converts to one (webidl/#js-dictionary).
void defineMember(PrJsRealm* realm, PrJsObject* object, PrStringView name, PrJsValue value) {
    prJsObjectDefine(prJsRealmHeap(realm), object, name, value, PrJsAttribute_All);
}

PrJsObject* timingObject(PrJsRealm* realm, const PrCssEffectTiming& timing) {
    PrJsObject* object = prJsObjectCreateInheriting(prJsRealmHeap(realm), prJsRealmObjectPrototype(realm));
    defineMember(realm, object, "delay", prJsNumber(timing.delay));
    defineMember(realm, object, "direction", text(realm, kDirections[timing.direction]));
    defineMember(realm, object, "duration",
        prF64IsNan(timing.duration) ? text(realm, "auto") : prJsNumber(timing.duration));
    defineMember(realm, object, "easing", text(realm, timing.easing));
    defineMember(realm, object, "endDelay", prJsNumber(timing.endDelay));
    defineMember(realm, object, "fill", text(realm, kFills[timing.fill]));
    defineMember(realm, object, "iterationStart", prJsNumber(timing.iterationStart));
    defineMember(realm, object, "iterations", prJsNumber(timing.iterations));
    return object;
}

bool effectGetTiming(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssKeyframeEffect* effect = thisEffect(call);
    if (effect == nullptr)
        return false;
    PrCssEffectTiming timing = {};
    prCssKeyframeEffectTiming(effect, &timing);
    return prJsCallReturn(call, prJsObjectValue(timingObject(prJsCallRealm(call), timing)));
}

bool effectGetComputedTiming(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssKeyframeEffect* effect = thisEffect(call);
    if (effect == nullptr)
        return false;
    PrCssEffectTiming timing = {};
    PrCssComputedTiming computed = {};
    prCssKeyframeEffectComputedTiming(effect, &timing, &computed);
    PrJsObject* object = timingObject(realm, timing);
    // On a progress-based timeline, the times are percentages
    // (web-animations-2/#dom-animationeffect-getcomputedtiming).
    PrCssAnimation* animation = prCssKeyframeEffectAnimation(effect);
    bool percent = animation != nullptr && isProgress(prCssAnimationTimeline(animation));
    if (percent)
        defineMember(realm, object, "duration", numberish(realm, timing.duration, true));
    // With no parent group, the effect's start time is zero (web-animations-2/#dom-computedeffecttiming-starttime).
    defineMember(realm, object, "startTime", numberish(realm, 0, percent));
    defineMember(realm, object, "endTime", numberish(realm, computed.endTime, percent));
    defineMember(realm, object, "activeDuration", numberish(realm, computed.activeDuration, percent));
    defineMember(realm, object, "localTime", numberish(realm, computed.localTime, percent));
    defineMember(realm, object, "progress", nullableNumber(computed.progress));
    defineMember(realm, object, "currentIteration", nullableNumber(computed.currentIteration));
    return prJsCallReturn(call, prJsObjectValue(object));
}

bool effectUpdateTiming(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssKeyframeEffect* effect = thisEffect(call);
    if (effect == nullptr)
        return false;
    PrCssEffectTiming timing = {};
    prCssKeyframeEffectTiming(effect, &timing);
    PrCssTimingMembers members = 0;
    if (!readTiming(realm, prJsCallArg(call, 0), &timing, &members))
        return false;
    PrStatus status = prCssKeyframeEffectUpdateTiming(effect, &timing, members);
    return status == PrStatus_Ok || throwStatus(realm, status);
}

// The options of a KeyframeEffect or of animate(): a duration, or a dictionary of timing and of the effect's composite,
// iterationComposite and pseudoElement. animate() also reads id and timeline, and checks rangeStart and rangeEnd. The
// strings live in the current scope.
struct EffectOptions {
    PrCssEffectTiming timing;
    PrCssComposite composite;
    PrCssComposite iterationComposite;
    PrStringView pseudo;
    PrStringView id;
    bool hasId;
    PrJsValue timeline;         // animate()'s timeline member, as given

    // animate()'s rangeStart and rangeEnd members as CSS text, which are empty if not given.
    PrTextBuffer range[2];

    void reset() {
        prTextBufferReset(&range[0]);
        prTextBufferReset(&range[1]);
    }
};

EffectOptions effectOptionsDefault() {
    return {
        .timing = prCssEffectTimingDefault(),
        .composite = PrCssComposite_Replace,
        .iterationComposite = PrCssComposite_Replace,
        .pseudo = {},
        .id = {},
        .hasId = false,
        .timeline = prJsUndefined(),
        .range = {},
    };
}

// Reads a boundary of an attachment range, its end if `end`, as CSS text into `out`, and throws a TypeError if it is
// not a valid one (prCssAnimationRangeValid) (web-animations-2/#dom-keyframeanimationoptions-rangestart). The boundary
// is a string, a typed value, which reads as its CSS text, or a TimelineRangeOffset, which reads as its range name
// followed by its offset.
bool readRange(PrJsRealm* realm, PrJsValue value, bool end, PrTextBuffer* out) {
    PrJsValue rangeName = prJsUndefined();
    PrJsValue offset = prJsUndefined();
    if (prJsValueObject(value) != nullptr && (!prJsValueProperty(realm, value, "rangeName", &rangeName) ||
            !prJsValueProperty(realm, value, "offset", &offset)))
        return false;
    bool dictionary = !prJsValueIsUndefined(rangeName) || !prJsValueIsUndefined(offset);
    const PrJsValue parts[] = {dictionary ? rangeName : prJsUndefined(), dictionary ? offset : value};
    bool ok = true;
    for (PrJsValue part : parts) {
        PrStringView read = {};
        if (!ok || prJsValueIsUndefined(part) || prJsValueIsNull(part))
            continue;
        ok = prJsValueToString(realm, part, &read);
        if (prTextBufferView(out).size != 0)
            prTextBufferAppendChar(out, ' ');
        prTextBufferAppend(out, read);
    }
    if (ok && !prCssAnimationRangeValid(end, prTextBufferView(out)))
        ok = typeError(realm, "The range is not a valid range");
    return ok;
}

// Reads animate()'s range boundary `name`, its end if `end`, into `out`, which stays empty if it is not given.
bool readRangeOption(PrJsRealm* realm, PrJsValue options, PrStringView name, bool end, PrTextBuffer* out) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, options, name, &value))
        return false;
    return prJsValueIsUndefined(value) || readRange(realm, value, end, out);
}

bool readComposite(PrJsRealm* realm, PrJsValue options, PrStringView name, PrCssComposite* out) {
    PrJsValue value = prJsUndefined();
    uint32_t composite = 0;
    if (!prJsValueProperty(realm, options, name, &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    // CompositeOperation, which has no auto.
    if (!readEnum(realm, value, kComposites, 3, &composite))
        return false;
    *out = PrCssComposite(composite);
    return true;
}

bool readEffectOptions(PrJsRealm* realm, PrJsValue options, bool animate, EffectOptions* out) {
    if (prJsValueIsUndefined(options) || prJsValueIsNull(options))
        return true;
    // Any other value that is not an object is the union's duration (webidl/#es-union), as ToNumber converts it.
    if (prJsValueObject(options) == nullptr) {
        if (!prJsValueToNumber(realm, options, &out->timing.duration))
            return false;
        return !prF64IsNan(out->timing.duration) || typeError(realm, "The duration is NaN");
    }
    // KeyframeEffectOptions inherits EffectTiming, whose members come first. Then composite, iterationComposite and
    // pseudoElement, and for animate() id and timeline.
    PrCssTimingMembers members = 0;
    PrJsValue value = prJsUndefined();
    if (!readTiming(realm, options, &out->timing, &members) ||
            !readComposite(realm, options, "composite", &out->composite) ||
            !readComposite(realm, options, "iterationComposite", &out->iterationComposite) ||
            !prJsValueProperty(realm, options, "pseudoElement", &value))
        return false;
    if (!prJsValueIsUndefined(value) && !prJsValueIsNull(value) && !prJsValueToString(realm, value, &out->pseudo))
        return false;
    if (!animate)
        return true;
    if (!prJsValueProperty(realm, options, "id", &value))
        return false;
    out->hasId = !prJsValueIsUndefined(value);
    if (out->hasId && !prJsValueToString(realm, value, &out->id))
        return false;
    return prJsValueProperty(realm, options, "timeline", &out->timeline) &&
        readRangeOption(realm, options, "rangeStart", false, &out->range[0]) &&
        readRangeOption(realm, options, "rangeEnd", true, &out->range[1]);
}

// A keyframe effect of `target` from a keyframes argument and options, with one reference that the caller holds, or
// null with an exception pending.
PrCssKeyframeEffect* PR_NULLABLE makeEffect(PrJsRealm* realm, PrDomDocument* document,
        PrDomElement* PR_NULLABLE target, PrJsValue keyframes, const EffectOptions& options) {
    ReadKeyframes read = {.realm = realm, .frames = {}, .properties = {}, .keyframes = {}, .views = {}};
    PrCssKeyframeEffect* effect = nullptr;
    if (readKeyframes(realm, keyframes, &read)) {
        PrStatus status = prCssKeyframeEffectCreate(document, target, options.pseudo, read.build(), read.frames.count,
            &options.timing, &effect);
        if (status != PrStatus_Ok)
            throwStatus(realm, status);
    }
    read.reset();
    if (effect == nullptr)
        return nullptr;
    prCssKeyframeEffectSetComposite(effect, options.composite);
    prCssKeyframeEffectSetIterationComposite(effect, options.iterationComposite);
    return effect;
}

// web-animations-1/#dom-keyframeeffect-keyframeeffect, and new KeyframeEffect(source), which copies the source
// (web-animations-1/#dom-keyframeeffect-keyframeeffect-source). The options are read before the keyframes.
bool keyframeEffectConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "KeyframeEffect's constructor must be called with new");
    if (prJsCallArgCount(call) < 1)
        return typeError(realm, "KeyframeEffect's constructor takes a target");
    PrDomDocument* document = globalDocument(binding);
    if (document == nullptr)
        return false;
    PrCssKeyframeEffect* effect = nullptr;
    void* source = prJsValueHandle(prJsCallArg(call, 0), &kKeyframeEffectClass);
    if (prJsCallArgCount(call) == 1 && source != nullptr) {
        effect = prCssKeyframeEffectClone(effectOf(source));
    } else {
        PrDomElement* target = nullptr;
        EffectOptions options = effectOptionsDefault();
        if (!readTarget(realm, prJsCallArg(call, 0), &target) || !readEffectOptions(realm, prJsCallArg(call, 2), false, &options))
            return false;
        effect = makeEffect(realm, document, target, prJsCallArg(call, 1), options);
        if (effect == nullptr)
            return false;
    }
    PrJsValue wrapper = effectValue(realm, effect);
    prCssKeyframeEffectRelease(effect);
    return prJsCallReturn(call, wrapper);
}

PrCssKeyframeEffect* PR_NULLABLE thisKeyframeEffect(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kKeyframeEffectClass);
    return handle != nullptr ? effectOf(handle) : nullptr;
}

bool effectTarget(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssKeyframeEffect* effect = thisKeyframeEffect(call);
    if (effect == nullptr)
        return false;
    PrDomElement* target = prCssKeyframeEffectTarget(effect);
    if (target == nullptr)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call,
        prJsObjectValue(prDomJsWrap(bindingOf(context)->dom, prDomElementAsEventTarget(target))));
}

bool effectSetTarget(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssKeyframeEffect* effect = thisKeyframeEffect(call);
    PrDomElement* target = nullptr;
    if (effect == nullptr || !readTarget(prJsCallRealm(call), prJsCallArg(call, 0), &target))
        return false;
    prCssKeyframeEffectSetTarget(effect, target);
    return true;
}

bool effectPseudoElement(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssKeyframeEffect* effect = thisKeyframeEffect(call);
    if (effect == nullptr)
        return false;
    PrStringView pseudo = prCssKeyframeEffectPseudoElement(effect);
    return prJsCallReturn(call, pseudo.data != nullptr ? text(prJsCallRealm(call), pseudo) : prJsNull());
}

bool effectSetPseudoElement(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssKeyframeEffect* effect = thisKeyframeEffect(call);
    PrJsValue value = prJsCallArg(call, 0);
    PrStringView pseudo = {};
    if (effect == nullptr || (!prJsValueIsNull(value) && !prJsValueToString(realm, value, &pseudo)))
        return false;
    PrStatus status = prCssKeyframeEffectSetPseudoElement(effect, pseudo);
    return status == PrStatus_Ok || throwStatus(realm, status);
}

// composite and iterationComposite, by `Get` and `Set`. An assignment of a value outside the enumeration is ignored
// (webidl/#js-enumeration).
template <PrCssComposite (*Get)(const PrCssKeyframeEffect*)>
bool effectComposite(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssKeyframeEffect* effect = thisKeyframeEffect(call);
    return effect != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), kComposites[Get(effect)]));
}

template <void (*Set)(PrCssKeyframeEffect*, PrCssComposite)>
bool effectSetComposite(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssKeyframeEffect* effect = thisKeyframeEffect(call);
    PrStringView value = {};
    if (effect == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &value))
        return false;
    for (uint32_t i = 0; i < 3; ++i) {
        if (value == kComposites[i])
            Set(effect, PrCssComposite(i));
    }
    return true;
}

bool effectGetKeyframes(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssKeyframeEffect* effect = thisKeyframeEffect(call);
    if (effect == nullptr)
        return false;
    PrCssKeyframeList* frames = prCssKeyframeListCreate();
    prCssKeyframeEffectKeyframes(effect, frames);
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < prCssKeyframeListCount(frames); ++i) {
        PrCssComputedKeyframe frame = prCssKeyframeListFrame(frames, i);
        PrJsObject* item = prJsObjectCreateInheriting(prJsRealmHeap(realm), prJsRealmObjectPrototype(realm));
        // A timeline offset is a TimelineRangeOffset, and its computed offset is null where the animation has no
        // timeline with its range (web-animations-2/#keyframe-offset-type).
        PrJsValue offset = nullableNumber(frame.offset);
        if (frame.range != PrCssKeyword_Normal) {
            PrJsObject* range = prJsObjectCreateInheriting(prJsRealmHeap(realm), prJsRealmObjectPrototype(realm));
            defineMember(realm, range, "rangeName", text(realm, prCssKeywordName(frame.range)));
            defineMember(realm, range, "offset", cssJsUnitValue(realm, frame.rangeOffset, PrCssUnit_Percent));
            offset = prJsObjectValue(range);
        }
        defineMember(realm, item, "offset", offset);
        defineMember(realm, item, "computedOffset", frame.unresolved ? prJsNull() : prJsNumber(frame.computedOffset));
        defineMember(realm, item, "easing", text(realm, frame.easing));
        defineMember(realm, item, "composite", text(realm, kComposites[frame.composite]));
        for (uint32_t k = 0; k < frame.propertyCount; ++k) {
            PrStringView name = {};
            PrStringView value = {};
            prCssKeyframeListProperty(frames, i, k, &name, &value);
            PrRawString idl = idlPropertyName(name);
            defineMember(realm, item, prRawStringView(&idl), text(realm, value));
            prRawStringReset(&idl);
        }
        prJsArrayPush(array, prJsObjectValue(item));
    }
    prCssKeyframeListDestroy(frames);
    return prJsCallReturn(call, prJsObjectValue(array));
}

bool effectSetKeyframes(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssKeyframeEffect* effect = thisKeyframeEffect(call);
    if (effect == nullptr)
        return false;
    ReadKeyframes read = {.realm = realm, .frames = {}, .properties = {}, .keyframes = {}, .views = {}};
    bool ok = readKeyframes(realm, prJsCallArg(call, 0), &read);
    PrStatus status = ok ? prCssKeyframeEffectSetKeyframes(effect, read.build(), read.frames.count) : PrStatus_Ok;
    read.reset();
    if (!ok)
        return false;
    return status == PrStatus_Ok || throwStatus(realm, status);
}

// ---------------------------------------------------------------------------------------------------------------------
// Animation

// An AnimationTimeline?, which a timeline or null gives.
bool readTimeline(PrJsRealm* realm, PrJsValue value, PrCssTimeline* PR_NULLABLE* out) {
    *out = nullptr;
    if (prJsValueIsNull(value))
        return true;
    void* handle = prJsValueHandle(value, &kTimelineClass);
    *out = handle != nullptr ? timelineOf(handle) : nullptr;
    return *out != nullptr || typeError(realm, "The value is not an AnimationTimeline");
}

// An AnimationEffect?, which an effect or null gives.
bool readEffect(PrJsRealm* realm, PrJsValue value, PrCssKeyframeEffect* PR_NULLABLE* out) {
    *out = nullptr;
    if (prJsValueIsNull(value) || prJsValueIsUndefined(value))
        return true;
    void* handle = prJsValueHandle(value, &kEffectClass);
    *out = handle != nullptr ? effectOf(handle) : nullptr;
    return *out != nullptr || typeError(realm, "The value is not an AnimationEffect");
}

// web-animations-1/#dom-animation-animation: Animation(effect, timeline). A timeline that is not given is the
// document's.
bool animationConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "Animation's constructor must be called with new");
    PrCssKeyframeEffect* effect = nullptr;
    if (!readEffect(realm, prJsCallArg(call, 0), &effect))
        return false;
    PrDomDocument* document = globalDocument(binding);
    if (document == nullptr)
        return false;
    PrCssTimeline* timeline = prCssDocumentTimeline(document);
    PrJsValue given = prJsCallArg(call, 1);
    if (!prJsValueIsUndefined(given) && !readTimeline(realm, given, &timeline))
        return false;
    PrCssAnimation* animation = prCssAnimationCreate(document, effect, timeline);
    observeTimeline(binding, timeline);
    PrJsValue wrapper = animationValue(binding, animation);
    prCssAnimationRelease(animation);
    return prJsCallReturn(call, wrapper);
}

bool animationId(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    return animation != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prCssAnimationId(animation)));
}

bool animationSetId(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    PrStringView id = {};
    if (animation == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &id))
        return false;
    prCssAnimationSetId(animation, id);
    return true;
}

bool animationEffect(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    return animation != nullptr &&
        prJsCallReturn(call, effectValue(prJsCallRealm(call), prCssAnimationEffect(animation)));
}

bool animationSetEffect(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    PrCssKeyframeEffect* effect = nullptr;
    if (animation == nullptr || !readEffect(prJsCallRealm(call), prJsCallArg(call, 0), &effect))
        return false;
    prCssAnimationSetEffect(animation, effect);
    return true;
}

bool animationTimeline(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    return animation != nullptr &&
        prJsCallReturn(call, timelineValue(prJsCallRealm(call), prCssAnimationTimeline(animation)));
}

bool animationSetTimeline(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    PrCssTimeline* timeline = nullptr;
    if (animation == nullptr || !readTimeline(prJsCallRealm(call), prJsCallArg(call, 0), &timeline))
        return false;
    prCssAnimationSetTimeline(animation, timeline);
    observeTimeline(bindingOf(context), timeline);
    return true;
}

// startTime and currentTime, by `Get` and `Set`: a CSSNumberish?, of which null is unresolved, in milliseconds, or as a
// percentage on a progress-based timeline (web-animations-2/#dom-animation-currenttime).
template <double (*Get)(const PrCssAnimation*)>
bool animationTime(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    return animation != nullptr && prJsCallReturn(call,
        numberish(prJsCallRealm(call), Get(animation), isProgress(prCssAnimationTimeline(animation))));
}

template <PrStatus (*Set)(PrCssAnimation*, double)>
bool animationSetTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssAnimation* animation = thisAnimation(call);
    double time = 0;
    if (animation == nullptr || !readNumberish(bindingOf(context), prJsCallArg(call, 0),
            isProgress(prCssAnimationTimeline(animation)), &time))
        return false;
    return Set(animation, time) == PrStatus_Ok || typeError(realm, "The current time cannot be made unresolved");
}

// rangeStart and rangeEnd (web-animations-2/#dom-animation-rangestart): the string normal, or a TimelineRangeOffset.
template <bool End>
bool animationRange(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssAnimation* animation = thisAnimation(call);
    if (animation == nullptr)
        return false;
    PrTextBuffer name = {};
    PrTextBuffer offset = {};
    PrJsValue result = prJsUndefined();
    if (!prCssAnimationRange(animation, End, &name, &offset)) {
        result = text(realm, "normal");
    } else {
        PrJsObject* object = prJsObjectCreateInheriting(prJsRealmHeap(realm), prJsRealmObjectPrototype(realm));
        PrStringView range = prTextBufferView(&name);
        defineMember(realm, object, "rangeName", range.size != 0 ? text(realm, range) : prJsNull());
        PrJsValue numeric = cssJsNumericParse(binding, prTextBufferView(&offset));
        defineMember(realm, object, "offset", numeric);
        result = prJsObjectValue(object);
    }
    prTextBufferReset(&name);
    prTextBufferReset(&offset);
    return !prJsExceptionPending(binding->heap) && prJsCallReturn(call, result);
}

template <bool End>
bool animationSetRange(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssAnimation* animation = thisAnimation(call);
    if (animation == nullptr)
        return false;
    PrTextBuffer range = {};
    bool ok = readRange(realm, prJsCallArg(call, 0), End, &range) &&
        (prCssAnimationSetRange(animation, End, prTextBufferView(&range)) == PrStatus_Ok ||
            typeError(realm, "The range is not a valid range"));
    prTextBufferReset(&range);
    return ok;
}

bool animationPlaybackRate(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    return animation != nullptr && prJsCallReturn(call, prJsNumber(prCssAnimationPlaybackRate(animation)));
}

bool animationSetPlaybackRate(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    double rate = 0;
    if (animation == nullptr || !readFiniteNumber(prJsCallRealm(call), prJsCallArg(call, 0), &rate))
        return false;
    prCssAnimationSetPlaybackRate(animation, rate);
    return true;
}

bool animationPlayState(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    if (animation != nullptr)
        prCssAnimationUpdateOwnerStyle(animation);
    return animation != nullptr &&
        prJsCallReturn(call, text(prJsCallRealm(call), kPlayStates[prCssAnimationPlayState(animation)]));
}

bool animationReplaceState(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    return animation != nullptr &&
        prJsCallReturn(call, text(prJsCallRealm(call), kReplaceStates[prCssAnimationReplaceState(animation)]));
}

bool animationPending(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    if (animation != nullptr)
        prCssAnimationUpdateOwnerStyle(animation);
    return animation != nullptr && prJsCallReturn(call, prJsBool(prCssAnimationPending(animation)));
}

// ready and finished, by `Which`.
template <PrCssAnimationPromise Which>
bool animationPromise(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrCssAnimation* animation = thisAnimation(call);
    if (animation == nullptr)
        return false;
    if (PrDomDocument* document = prDomJsGlobalDocument(binding->dom))
        observeAnimations(binding, document);
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, promiseOf(wrapper, animation, Which));
}

// cancel and persist, which cannot fail.
template <void (*Control)(PrCssAnimation*)>
bool animationControl(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    if (animation == nullptr)
        return false;
    Control(animation);
    return true;
}

// play, pause, reverse and commitStyles, whose refusal is an InvalidStateError, and finish, whose refusal is that of
// its status.
template <PrStatus (*Control)(PrCssAnimation*), bool Finish>
bool animationCheckedControl(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssAnimation* animation = thisAnimation(call);
    if (animation == nullptr)
        return false;
    PrStatus status = Control(animation);
    if (status == PrStatus_Ok)
        return true;
    return throwStatus(realm, Finish ? status : PrStatus_InvalidState);
}

bool animationUpdatePlaybackRate(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    double rate = 0;
    if (animation == nullptr || !readFiniteNumber(prJsCallRealm(call), prJsCallArg(call, 0), &rate))
        return false;
    prCssAnimationUpdatePlaybackRate(animation, rate);
    return true;
}

// animationName of a CSSAnimation, and transitionProperty of a CSSTransition.
bool animationName(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimation* animation = thisAnimation(call);
    return animation != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), prCssAnimationName(animation)));
}

// ---------------------------------------------------------------------------------------------------------------------
// AnimationPlaybackEvent (web-animations-1/#the-animationplaybackevent-interface), TransitionEvent
// (css-transitions-1/#interface-transitionevent) and AnimationEvent (css-animations-1/#interface-animationevent)

const PrJsHostClass* PR_NULLABLE eventClassOf(void* PR_NULLABLE, PrDomEvent* event, const PrJsHostClass* base) {
    (void)base;
    if (prCssAnimationPlaybackEventFromEvent(event) != nullptr)
        return &kPlaybackEventClass;
    if (prCssTransitionEventQuery(event) != nullptr)
        return &kTransitionEventClass;
    if (prCssAnimationEventQuery(event) != nullptr)
        return &kAnimationEventClass;
    return nullptr;
}

// The type and the init dictionary of an event's constructor, which must be called with new, and the members of
// EventInit.
bool eventArguments(PrJsCall* call, PrStringView* type, PrJsValue* dictionary, PrDomEventInit* out) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "an event's constructor must be called with new");
    *dictionary = prJsCallArg(call, 1);
    return prJsValueToString(realm, prJsCallArg(call, 0), type) && prDomJsEventInitRead(realm, *dictionary, out);
}

// Gives the call a new wrapper of `event`, of `hostClass`, which takes the place of the reference that the event was
// created with.
bool resultEvent(PrCssJs* binding, PrJsCall* call, const PrJsHostClass* hostClass, PrDomEvent* event) {
    PrJsObject* wrapper = prJsWrap(binding->realm, hostClass, event);
    prDomEventRelease(event);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// A CSSNumberish? time of AnimationPlaybackEventInit: a percentage if it is a CSSNumericValue of percentages, and
// otherwise milliseconds.
bool readEventTime(PrCssJs* binding, PrJsValue value, double* out, bool* percent) {
    *percent = false;
    if (cssJsIsNumeric(value) && cssJsNumericTo(binding, value, PrCssUnit_Percent, out)) {
        *percent = true;
        return true;
    }
    return !prJsExceptionPending(binding->heap) && readNumberish(binding, value, false, out);
}

// AnimationPlaybackEventInit's members, currentTime and timelineTime, after those of EventInit.
bool playbackEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrJsValue value = prJsUndefined();
    PrCssAnimationPlaybackEventInit init = prCssAnimationPlaybackEventInitDefault();
    if (!eventArguments(call, &type, &dictionary, &init.event) || !member(realm, dictionary, "currentTime", &value) ||
            !readEventTime(binding, value, &init.currentTime, &init.currentPercent) ||
            !member(realm, dictionary, "timelineTime", &value) ||
            !readEventTime(binding, value, &init.timelineTime, &init.timelinePercent))
        return false;
    return resultEvent(binding, call, &kPlaybackEventClass,
        prCssAnimationPlaybackEventAsEvent(prCssAnimationPlaybackEventCreate(type, &init)));
}

// TransitionEventInit's and AnimationEventInit's members, after those of EventInit, in lexicographic order: the name
// member comes before elapsedTime in AnimationEventInit (animationName), and after it in TransitionEventInit
// (propertyName). elapsedTime is a double (webidl/#js-double).
template <bool Transition>
bool cssEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView type = {};
    PrJsValue dictionary = prJsUndefined();
    PrJsValue name = prJsUndefined();
    PrJsValue elapsed = prJsUndefined();
    PrJsValue pseudo = prJsUndefined();
    PrCssAnimationEventInit init = prCssAnimationEventInitDefault();
    PrStringView nameMember = Transition ? "propertyName" : "animationName";
    if (!eventArguments(call, &type, &dictionary, &init.event) ||
            (!Transition && !member(realm, dictionary, nameMember, &name)) ||
            !member(realm, dictionary, "elapsedTime", &elapsed) ||
            (!prJsValueIsUndefined(elapsed) && !readFiniteNumber(realm, elapsed, &init.elapsedTime)) ||
            (Transition && !member(realm, dictionary, nameMember, &name)) ||
            (!prJsValueIsUndefined(name) && !prJsValueToString(realm, name, &init.name)) ||
            !member(realm, dictionary, "pseudoElement", &pseudo) ||
            (!prJsValueIsUndefined(pseudo) && !prJsValueToString(realm, pseudo, &init.pseudoElement)))
        return false;
    if (Transition)
        return resultEvent(binding, call, &kTransitionEventClass,
            prCssTransitionEventAsEvent(prCssTransitionEventCreate(type, &init)));
    return resultEvent(binding, call, &kAnimationEventClass, prCssAnimationEventAsEvent(prCssAnimationEventCreate(type, &init)));
}

PrCssAnimationPlaybackEvent* PR_NULLABLE thisPlaybackEvent(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kPlaybackEventClass);
    return handle != nullptr ? prCssAnimationPlaybackEventFromEvent(static_cast<PrDomEvent*>(handle)) : nullptr;
}

// currentTime and timelineTime, by `Get`.
template <double (*Get)(const PrCssAnimationPlaybackEvent*, bool* PR_NULLABLE)>
bool playbackEventTime(void* PR_NULLABLE, PrJsCall* call) {
    PrCssAnimationPlaybackEvent* event = thisPlaybackEvent(call);
    bool percent = false;
    return event != nullptr && prJsCallReturn(call, numberish(prJsCallRealm(call), Get(event, &percent), percent));
}

// The members of a TransitionEvent and of an AnimationEvent, by `Get`, of an event that `Query` casts.
template <typename T, T* PR_NULLABLE (*Query)(PrDomEvent* PR_NULLABLE), const PrJsHostClass* Class,
        PrStringView (*Get)(const T*)> bool cssEventText(void* PR_NULLABLE, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, Class);
    T* event = handle != nullptr ? Query(static_cast<PrDomEvent*>(handle)) : nullptr;
    return event != nullptr && prJsCallReturn(call, text(prJsCallRealm(call), Get(event)));
}

template <typename T, T* PR_NULLABLE (*Query)(PrDomEvent* PR_NULLABLE), const PrJsHostClass* Class,
        double (*Get)(const T*)> bool cssEventNumber(void* PR_NULLABLE, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, Class);
    T* event = handle != nullptr ? Query(static_cast<PrDomEvent*>(handle)) : nullptr;
    return event != nullptr && prJsCallReturn(call, prJsNumber(Get(event)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Animatable and DocumentOrShadowRoot (web-animations-1/#the-animatable-interface-mixin)

PrDomNode* PR_NULLABLE thisNode(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kDomJsNodeClass);
    return handle != nullptr ? prDomNodeQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// web-animations-1/#dom-animatable-animate
bool elementAnimate(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomNode* node = thisNode(call);
    PrDomElement* element = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (element == nullptr)
        return node == nullptr ? false : typeError(realm, "Illegal invocation");
    PrDomDocument* document = prDomNodeOwnerDocument(node);
    EffectOptions options = effectOptionsDefault();
    if (!readEffectOptions(realm, prJsCallArg(call, 1), true, &options)) {
        options.reset();
        return false;
    }
    PrCssKeyframeEffect* effect = makeEffect(realm, document, element, prJsCallArg(call, 0), options);
    PrCssTimeline* timeline = prCssDocumentTimeline(document);
    if (effect == nullptr ||
            (!prJsValueIsUndefined(options.timeline) && !readTimeline(realm, options.timeline, &timeline))) {
        prCssKeyframeEffectRelease(effect);
        options.reset();
        return false;
    }
    observeAnimations(binding, document);
    observeTimeline(binding, timeline);
    PrCssAnimation* animation = prCssAnimationCreate(document, effect, timeline);
    prCssKeyframeEffectRelease(effect);
    if (options.hasId)
        prCssAnimationSetId(animation, options.id);
    // The range is set before the animation plays, whose start time aligns to it.
    for (uint32_t end = 0; end < 2; ++end) {
        if (prTextBufferView(&options.range[end]).size != 0)
            prCssAnimationSetRange(animation, end != 0, prTextBufferView(&options.range[end]));
    }
    options.reset();
    PrStatus status = prCssAnimationPlay(animation);
    bool ok = status == PrStatus_Ok ? prJsCallReturn(call, animationValue(binding, animation)) : throwStatus(realm, status);
    prCssAnimationRelease(animation);
    return ok;
}

// The animations of `root`, or of the document, as an array, of which `keep` keeps those that it accepts.
template <typename Keep>
PrJsObject* animationsArray(PrCssJs* binding, PrDomDocument* document, PrDomElement* PR_NULLABLE root, bool subtree,
        Keep keep) {
    observeAnimations(binding, document);
    RawArray<PrCssAnimation*> animations = {};
    animations.resize(prCssDocumentAnimations(document, root, subtree, nullptr, 0));
    animations.count = prCssDocumentAnimations(document, root, subtree, animations.data, animations.count);
    PrJsObject* array = prJsObjectCreateArray(binding->realm);
    for (uint32_t i = 0; i < animations.count; ++i) {
        if (keep(animations.data[i]))
            prJsArrayPush(array, animationValue(binding, animations.data[i]));
        prCssAnimationRelease(animations.data[i]);
    }
    animations.reset();
    return array;
}

// web-animations-1/#dom-animatable-getanimations, whose GetAnimationsOptions has subtree.
bool elementGetAnimations(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    PrDomNode* node = thisNode(call);
    PrDomElement* element = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (element == nullptr)
        return node == nullptr ? false : typeError(realm, "Illegal invocation");
    PrJsValue options = prJsCallArg(call, 0);
    PrJsValue subtree = prJsUndefined();
    if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options) && prJsValueObject(options) == nullptr)
        return typeError(realm, "The options are not a dictionary");
    if (!member(realm, options, "subtree", &subtree))
        return false;
    PrJsObject* array = animationsArray(binding, prDomNodeOwnerDocument(node), element, prJsValueToBoolean(subtree),
        [](PrCssAnimation*) { return true; });
    return prJsCallReturn(call, prJsObjectValue(array));
}

// DocumentOrShadowRoot's getAnimations: a document's are all of its animations, and a shadow root's are those whose
// targets are in its tree.
bool documentGetAnimations(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrDomNode* node = thisNode(call);
    if (node == nullptr)
        return false;
    PrDomEventTarget* target = prDomNodeAsEventTarget(node);
    if (PrDomDocument* document = prDomDocumentQuery(target)) {
        PrJsObject* array = animationsArray(binding, document, nullptr, true, [](PrCssAnimation*) { return true; });
        return prJsCallReturn(call, prJsObjectValue(array));
    }
    PrDomShadowRoot* shadow = prDomShadowRootQuery(target);
    if (shadow == nullptr)
        return typeError(prJsCallRealm(call), "Illegal invocation");
    PrDomElement* host = prDomShadowRootHost(shadow);
    auto inTree = [shadow](PrCssAnimation* animation) {
        PrCssKeyframeEffect* effect = prCssAnimationEffect(animation);
        PrDomElement* animated = effect != nullptr ? prCssKeyframeEffectTarget(effect) : nullptr;
        return animated != nullptr &&
            prDomNodeGetRootNode(prDomElementAsNode(animated), false) == prDomShadowRootAsNode(shadow);
    };
    PrJsObject* array = animationsArray(binding, prDomNodeOwnerDocument(node), host, true, inTree);
    return prJsCallReturn(call, prJsObjectValue(array));
}

// web-animations-1/#dom-document-timeline: the document's timeline, which lives as long as the document.
bool documentTimeline(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrDomNode* node = thisNode(call);
    PrDomDocument* document = node != nullptr ? prDomDocumentQuery(prDomNodeAsEventTarget(node)) : nullptr;
    if (document == nullptr)
        return node == nullptr ? false : typeError(prJsCallRealm(call), "Illegal invocation");
    observeAnimations(binding, document);
    return prJsCallReturn(call, timelineValue(binding->realm, prCssDocumentTimeline(document)));
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

constexpr PrJsMember kTimelineMembers[] = {
    jsAttribute("currentTime", timelineCurrentTime),
    jsAttribute("duration", timelineDuration),
};

constexpr PrJsMember kScrollTimelineMembers[] = {
    jsAttribute("source", scrollTimelineSource),
    jsAttribute("axis", scrollTimelineAxis),
};

constexpr PrJsMember kViewTimelineMembers[] = {
    jsAttribute("subject", viewTimelineSubject),
    jsAttribute("startOffset", viewTimelineOffset<false>),
    jsAttribute("endOffset", viewTimelineOffset<true>),
};

constexpr PrJsMember kEffectMembers[] = {
    jsOperation("getTiming", 0, effectGetTiming),
    jsOperation("getComputedTiming", 0, effectGetComputedTiming),
    jsOperation("updateTiming", 0, effectUpdateTiming),
};

constexpr PrJsMember kKeyframeEffectMembers[] = {
    jsAttribute("target", effectTarget, effectSetTarget),
    jsAttribute("pseudoElement", effectPseudoElement, effectSetPseudoElement),
    jsAttribute("iterationComposite", effectComposite<prCssKeyframeEffectIterationComposite>,
        effectSetComposite<prCssKeyframeEffectSetIterationComposite>),
    jsAttribute("composite", effectComposite<prCssKeyframeEffectComposite>,
        effectSetComposite<prCssKeyframeEffectSetComposite>),
    jsOperation("getKeyframes", 0, effectGetKeyframes),
    jsOperation("setKeyframes", 1, effectSetKeyframes),
};

constexpr PrJsMember kAnimationMembers[] = {
    jsAttribute("id", animationId, animationSetId),
    jsAttribute("effect", animationEffect, animationSetEffect),
    jsAttribute("timeline", animationTimeline, animationSetTimeline),
    jsAttribute("startTime", animationTime<prCssAnimationStartTime>, animationSetTime<prCssAnimationSetStartTime>),
    jsAttribute("currentTime", animationTime<prCssAnimationCurrentTime>,
        animationSetTime<prCssAnimationSetCurrentTime>),
    jsAttribute("rangeStart", animationRange<false>, animationSetRange<false>),
    jsAttribute("rangeEnd", animationRange<true>, animationSetRange<true>),
    jsAttribute("playbackRate", animationPlaybackRate, animationSetPlaybackRate),
    jsAttribute("playState", animationPlayState),
    jsAttribute("replaceState", animationReplaceState),
    jsAttribute("pending", animationPending),
    jsAttribute("ready", animationPromise<PrCssAnimationPromise_Ready>, nullptr, PrJsMemberFlag_ReturnsPromise),
    jsAttribute("finished", animationPromise<PrCssAnimationPromise_Finished>, nullptr, PrJsMemberFlag_ReturnsPromise),
    jsOperation("cancel", 0, animationControl<prCssAnimationCancel>),
    jsOperation("finish", 0, animationCheckedControl<prCssAnimationFinish, true>),
    jsOperation("play", 0, animationCheckedControl<prCssAnimationPlay, false>),
    jsOperation("pause", 0, animationCheckedControl<prCssAnimationPause, false>),
    jsOperation("updatePlaybackRate", 1, animationUpdatePlaybackRate),
    jsOperation("reverse", 0, animationCheckedControl<prCssAnimationReverse, false>),
    jsOperation("persist", 0, animationControl<prCssAnimationPersist>),
    jsOperation("commitStyles", 0, animationCheckedControl<prCssAnimationCommitStyles, false>),
};

constexpr PrJsMember kCssAnimationMembers[] = {jsAttribute("animationName", animationName)};

constexpr PrJsMember kCssTransitionMembers[] = {jsAttribute("transitionProperty", animationName)};

constexpr PrJsMember kPlaybackEventMembers[] = {
    jsAttribute("currentTime", playbackEventTime<prCssAnimationPlaybackEventCurrentTime>),
    jsAttribute("timelineTime", playbackEventTime<prCssAnimationPlaybackEventTimelineTime>),
};

constexpr PrJsMember kTransitionEventMembers[] = {
    jsAttribute("propertyName", cssEventText<PrCssTransitionEvent, prCssTransitionEventQuery,
        &kTransitionEventClass, prCssTransitionEventPropertyName>),
    jsAttribute("elapsedTime", cssEventNumber<PrCssTransitionEvent, prCssTransitionEventQuery,
        &kTransitionEventClass, prCssTransitionEventElapsedTime>),
    jsAttribute("pseudoElement", cssEventText<PrCssTransitionEvent, prCssTransitionEventQuery,
        &kTransitionEventClass, prCssTransitionEventPseudoElement>),
};

constexpr PrJsMember kAnimationEventMembers[] = {
    jsAttribute("animationName", cssEventText<PrCssAnimationEvent, prCssAnimationEventQuery,
        &kAnimationEventClass, prCssAnimationEventAnimationName>),
    jsAttribute("elapsedTime", cssEventNumber<PrCssAnimationEvent, prCssAnimationEventQuery,
        &kAnimationEventClass, prCssAnimationEventElapsedTime>),
    jsAttribute("pseudoElement", cssEventText<PrCssAnimationEvent, prCssAnimationEventQuery,
        &kAnimationEventClass, prCssAnimationEventPseudoElement>),
};

constexpr PrJsMember kElementMembers[] = {
    jsOperation("animate", 1, elementAnimate),
    jsOperation("getAnimations", 0, elementGetAnimations),
};

constexpr PrJsMember kDocumentMembers[] = {
    jsAttribute("timeline", documentTimeline),
    jsOperation("getAnimations", 0, documentGetAnimations),
};

constexpr PrJsMember kShadowRootMembers[] = {jsOperation("getAnimations", 0, documentGetAnimations)};

template <size_t Count>
constexpr PrJsClassDesc classDesc(const PrJsHostClass* hostClass, PrJsNativeFn PR_NULLABLE constructor,
        uint32_t length, const PrJsMember (&members)[Count]) {
    return {
        .name = hostClass->name,
        .parent = hostClass->parent != nullptr ? hostClass->parent->name : PrStringView{},
        .hostClass = hostClass,
        .constructor = constructor,
        .length = length,
        .members = members,
        .memberCount = uint32_t(Count),
    };
}

constexpr PrJsClassDesc kInterfaces[] = {
    classDesc(&kTimelineClass, nullptr, 0, kTimelineMembers),
    {
        .name = "DocumentTimeline",
        .parent = "AnimationTimeline",
        .hostClass = &kDocumentTimelineClass,
        .constructor = documentTimelineConstruct,
    },
    classDesc(&kScrollTimelineClass, scrollTimelineConstruct, 0, kScrollTimelineMembers),
    classDesc(&kViewTimelineClass, viewTimelineConstruct, 0, kViewTimelineMembers),
    classDesc(&kEffectClass, nullptr, 0, kEffectMembers),
    classDesc(&kKeyframeEffectClass, keyframeEffectConstruct, 1, kKeyframeEffectMembers),
};

// Defines the interface of a derived class, whose constructor requires `length` arguments.
template <size_t Count>
void defineDerived(PrCssJs* binding, const PrJsHostClass* hostClass, PrJsNativeFn PR_NULLABLE constructor,
        uint32_t length, const PrJsMember (&members)[Count]) {
    const PrJsClassDesc desc = {
        .name = hostClass->name,
        .parent = hostClass->parent->name,
        .hostClass = hostClass,
        .constructor = constructor,
        .length = length,
        .members = members,
        .memberCount = uint32_t(Count),
    };
    prJsRealmDefineClass(binding->realm, &desc, binding);
}

} // namespace

void cssJsDefineAnimations(PrCssJs* binding) {
    PrJsRealm* realm = binding->realm;
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(realm, &interface, binding);

    // Animation, an EventTarget whose wrappers the DOM's binding makes, which asks the binding for their class, and the
    // animations of CSS that derive from it.
    defineDerived(binding, &kAnimationClass, animationConstruct, 0, kAnimationMembers);
    defineDerived(binding, &kCssAnimationClass, nullptr, 0, kCssAnimationMembers);
    defineDerived(binding, &kCssTransitionClass, nullptr, 0, kCssTransitionMembers);
    const PrDomEventHandler handlers[] = {
        PrDomEventHandler_onfinish,
        PrDomEventHandler_oncancel,
        PrDomEventHandler_onremove,
    };
    prDomJsDefineEventHandlers(binding->dom, "Animation", handlers, countOf(handlers));
    prDomJsAddTargetClassifier(binding->dom, animationClassOf, nullptr);

    defineDerived(binding, &kPlaybackEventClass, playbackEventConstruct, 1, kPlaybackEventMembers);
    defineDerived(binding, &kTransitionEventClass, cssEventConstruct<true>, 1, kTransitionEventMembers);
    defineDerived(binding, &kAnimationEventClass, cssEventConstruct<false>, 1, kAnimationEventMembers);
    prDomJsAddEventClassifier(binding->dom, eventClassOf, nullptr);

    jsExtendClass(realm, "Element", kElementMembers, binding);
    jsExtendClass(realm, "Document", kDocumentMembers, binding);
    jsExtendClass(realm, "ShadowRoot", kShadowRootMembers, binding);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
