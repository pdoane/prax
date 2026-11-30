// JavaScript binding of ECMA-402's Intl.Segmenter, over lib/intl's segmenters (pr/intl_segmenter.h): the Segmenter, the
// Segments that its segment method returns, and their iterators.
//
// ECMA-402 - https://tc39.es/ecma402/#segmenter-objects

#include "intl/js/src/intl_js_segmenter.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/intl_segmenter.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

namespace pr_impl {

namespace {

constexpr const char* kGranularities[] = {"grapheme", "word", "sentence"};

// A Segmenter: its locale's tag, and its segmenter.
struct Segmenter {
    PrRawString tag;
    PrIntlSegmenter* PR_NULLABLE segmenter;
};

constexpr PrJsHostClass kSegmenterClass = {
    .name = "Intl.Segmenter",
    .releaseFn = [](void* handle) {
        Segmenter* segmenter = static_cast<Segmenter*>(handle);
        prRawStringReset(&segmenter->tag);
        prIntlSegmenterDestroy(segmenter->segmenter);
        prMemoryFree(segmenter);
    },
};

Segmenter* PR_NULLABLE segmenterThis(PrJsCall* call, PrStringView method) {
    return static_cast<Segmenter*>(intlThis(call, &kSegmenterClass, method));
}

// Intl.Segmenter (ECMA-402 #sec-intl.segmenter).
bool segmenterConstruct(void* PR_NULLABLE, PrJsCall* call) {
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return intlThrow(realm, PrJsErrorKind_TypeError, "Intl.Segmenter is called without new");
    PrJsObject* prototype = nullptr;
    if (!intlPrototypeFrom(call, IntlClass_Segmenter, &prototype))
        return false;
    IntlLocaleList list = {};
    PrJsValue options = prJsUndefined();
    uint32_t matcher = 1;
    uint32_t granularity = 0;
    bool ok = intlCanonicalizeLocaleList(realm, prJsCallArg(call, 0), &list) &&
        intlOptionsObject(realm, prJsCallArg(call, 1), &options) &&
        intlEnumOption(realm, options, "localeMatcher", kIntlLocaleMatchers, 1, &matcher) &&
        intlEnumOption(realm, options, "granularity", kGranularities, 0, &granularity);
    if (ok) {
        PrIntlLocale locale =
            prIntlLocaleLookup(list.views.data, list.views.count, intlDefaultLocale(prJsRealmHeap(realm))).locale;
        Segmenter* segmenter = alloc<Segmenter>();
        *segmenter = {
            .tag = prRawStringCopy(prIntlLocaleTag(locale)),
            .segmenter = prIntlSegmenterCreate(locale, PrIntlGranularity(granularity)),
        };
        prJsCallReturn(call, prJsObjectValue(intlWrap(realm, IntlClass_Segmenter, &kSegmenterClass, segmenter,
            prototype)));
    }
    intlLocaleListReset(&list);
    return ok;
}

bool segmenterResolvedOptions(void* PR_NULLABLE, PrJsCall* call) {
    Segmenter* segmenter = segmenterThis(call, "Intl.Segmenter.prototype.resolvedOptions");
    if (segmenter == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "locale", prRawStringView(&segmenter->tag));
    intlDefineString(realm, result, "granularity", kGranularities[prIntlSegmenterGranularity(segmenter->segmenter)]);
    return prJsCallReturn(call, prJsObjectValue(result));
}

// ---------------------------------------------------------------------------------------------------------------------
// Segments (ECMA-402 #sec-segments-objects)

// A string's segments: the string as WTF-8, the UTF-16 index where each segment starts and the string's length after
// them, the byte where each starts and the text's size after them, and whether each segment is word-like, which word
// segments alone report. The wrapper keeps the string itself as its internal value.
struct Segments {
    PrRawString text;
    RawArray<uint32_t> starts;
    RawArray<uint32_t> offsets;
    RawArray<uint8_t> wordLike;
    bool words;
};

constexpr PrJsHostClass kSegmentsClass = {
    .name = "Segments",
    .releaseFn = [](void* handle) {
        Segments* segments = static_cast<Segments*>(handle);
        prRawStringReset(&segments->text);
        segments->starts.reset();
        segments->offsets.reset();
        segments->wordLike.reset();
        prMemoryFree(segments);
    },
};

// The internal value of a Segments' wrapper that holds its string ([[SegmentsString]]), and of an iterator's wrapper
// that holds its Segments.
constexpr uint32_t kInternalHeld = 0;

// Segments `input`, a string, as `segmenter` does (ECMA-402 #sec-createsegmentsobject): its text, each boundary mapped
// to its UTF-16 index. A code point of four bytes is two code units, and any other one.
PrJsValue newSegments(PrJsRealm* realm, const Segmenter& segmenter, PrJsValue input) {
    PrStringView text = prJsStringView(input);
    RawArray<uint32_t> units = {};
    units.resize(uint32_t(text.size + 1));
    uint32_t count = 0;
    for (size_t i = 0; i < text.size; ++i) {
        units.data[i] = count;
        uint8_t byte = uint8_t(text.data[i]);
        if ((byte & 0xc0) != 0x80)
            count += byte >= 0xf0 ? 2 : 1;
    }
    units.data[text.size] = count;
    Segments* segments = allocZeroed<Segments>();
    segments->words = prIntlSegmenterGranularity(segmenter.segmenter) == PrIntlGranularity_Word;
    for (size_t at = 0; at < text.size;) {
        size_t end = prIntlSegmenterNext(segmenter.segmenter, text, at);
        segments->starts.push(units.data[at]);
        segments->offsets.push(uint32_t(at));
        segments->wordLike.push(segments->words && prIntlSegmentIsWordLike(prStringSlice(text, at, end - at)));
        at = end;
    }
    segments->starts.push(count);
    segments->offsets.push(uint32_t(text.size));
    segments->text = prRawStringCopy(text);
    units.reset();
    PrJsObject* prototype = prJsValueObject(intlRealm(realm)->prototypes[IntlClass_Segments]);
    PrJsObject* wrapper = intlWrap(realm, IntlClass_Segments, &kSegmentsClass, segments, prototype);
    prJsWrapperSetInternal(wrapper, kInternalHeld, input);
    return prJsObjectValue(wrapper);
}

// Returns the data of the segment `index` of the Segments `object` (ECMA-402 #sec-createsegmentdataobject): its text,
// where it starts, the string, and for words whether it is word-like.
PrJsValue segmentData(PrJsRealm* realm, PrJsValue object, uint32_t index) {
    const Segments& segments = *static_cast<Segments*>(prJsValueHandle(object, &kSegmentsClass));
    // The segment is the string's code units from its start to its end, which its WTF-8 holds between the segment's
    // bytes.
    uint32_t at = segments.offsets.data[index];
    PrStringView text = prStringSlice(prRawStringView(&segments.text), at, segments.offsets.data[index + 1] - at);
    PrJsObject* result = intlObject(realm);
    intlDefineString(realm, result, "segment", text);
    intlDefine(realm, result, "index", prJsNumber(segments.starts.data[index]));
    intlDefine(realm, result, "input", prJsWrapperInternal(prJsValueObject(object), kInternalHeld));
    if (segments.words)
        intlDefine(realm, result, "isWordLike", prJsBool(segments.wordLike.data[index] != 0));
    return prJsObjectValue(result);
}

// %SegmentsPrototype%.containing (ECMA-402 #sec-%segmentsprototype%.containing): the segment that holds the code unit
// at `index`, or undefined for an index outside the string.
bool segmentsContaining(void* PR_NULLABLE, PrJsCall* call) {
    Segments* segments = static_cast<Segments*>(intlThis(call, &kSegmentsClass, "%Segments.prototype%.containing"));
    PrJsRealm* realm = prJsCallRealm(call);
    double index = 0;
    if (segments == nullptr || !prJsValueToNumber(realm, prJsCallArg(call, 0), &index))
        return false;
    index = prF64IsNan(index) ? 0 : prF64Trunc(index);
    uint32_t count = segments->starts.count - 1;
    if (index < 0 || count == 0 || index >= double(segments->starts.data[count]))
        return prJsCallReturn(call, prJsUndefined());
    uint32_t low = 0;
    uint32_t high = count;
    while (high - low > 1) {
        uint32_t middle = (low + high) / 2;
        if (double(segments->starts.data[middle]) <= index)
            low = middle;
        else
            high = middle;
    }
    return prJsCallReturn(call, segmentData(realm, prJsCallThis(call), low));
}

// ---------------------------------------------------------------------------------------------------------------------
// Segment iterators (ECMA-402 #sec-segment-iterator-objects)

// An iterator over a Segments' segments, which its wrapper keeps: the segment that it returns next.
struct SegmentIterator {
    uint32_t next;
};

constexpr PrJsHostClass kSegmentIteratorClass = {
    .name = "Segmenter String Iterator",
    .releaseFn = [](void* handle) { prMemoryFree(handle); },
};

// %SegmentsPrototype%[@@iterator] (ECMA-402 #sec-%segmentsprototype%-@@iterator).
bool segmentsIterator(void* PR_NULLABLE, PrJsCall* call) {
    if (intlThis(call, &kSegmentsClass, "%Segments.prototype%[@@iterator]") == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsObject* prototype = prJsValueObject(intlRealm(realm)->prototypes[IntlClass_SegmentIterator]);
    PrJsObject* wrapper =
        intlWrap(realm, IntlClass_SegmentIterator, &kSegmentIteratorClass, allocZeroed<SegmentIterator>(), prototype);
    prJsWrapperSetInternal(wrapper, kInternalHeld, prJsCallThis(call));
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// %SegmentIteratorPrototype%.next (ECMA-402 #sec-%segmentiteratorprototype%.next).
bool iteratorNext(void* PR_NULLABLE, PrJsCall* call) {
    SegmentIterator* iterator =
        static_cast<SegmentIterator*>(intlThis(call, &kSegmentIteratorClass, "%SegmentIteratorPrototype%.next"));
    if (iterator == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrJsValue held = prJsWrapperInternal(prJsValueObject(prJsCallThis(call)), kInternalHeld);
    const Segments& segments = *static_cast<Segments*>(prJsValueHandle(held, &kSegmentsClass));
    bool done = iterator->next + 1 >= segments.starts.count;
    PrJsObject* result = intlObject(realm);
    intlDefine(realm, result, "value", done ? prJsUndefined() : segmentData(realm, held, iterator->next++));
    intlDefine(realm, result, "done", prJsBool(done));
    return prJsCallReturn(call, prJsObjectValue(result));
}

// Intl.Segmenter.prototype.segment (ECMA-402 #sec-intl.segmenter.prototype.segment).
bool segmenterSegment(void* PR_NULLABLE, PrJsCall* call) {
    Segmenter* segmenter = segmenterThis(call, "Intl.Segmenter.prototype.segment");
    if (segmenter == nullptr)
        return false;
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView text = {};
    if (!prJsValueToString(realm, prJsCallArg(call, 0), &text))
        return false;
    return prJsCallReturn(call, newSegments(realm, *segmenter, prJsString(prJsRealmHeap(realm), text)));
}

constexpr PrJsMember kSegmenterMembers[] = {
    intlMethod("segment", 1, segmenterSegment),
    intlMethod("resolvedOptions", 0, segmenterResolvedOptions),
};

constexpr PrJsMember kSegmentsMembers[] = {intlMethod("containing", 1, segmentsContaining)};

constexpr PrJsMember kIteratorMembers[] = {intlMethod("next", 0, iteratorNext)};

// %Iterator.prototype% (ecma262/#sec-%iterator.prototype%-object), which an array iterator's prototype inherits.
PrJsObject* iteratorPrototype(PrJsRealm* realm) {
    PrJsObject* iterator = prJsObjectCreateArrayIterator(realm, prJsObjectCreateArray(realm));
    PrJsValue at = prJsObjectValue(iterator);
    for (int i = 0; i < 2; ++i) {
        PrJsValue args[] = {at};
        bool ok = prJsReflect(realm, PrJsProxyTrap_GetPrototypeOf, args, 1, &at);
        PR_ASSERT(ok);
        (void)ok;
    }
    return prJsValueObject(at);
}

} // namespace

void intlBindSegmenters(PrJsRealm* realm, IntlRealm* data, PrJsObject* intl) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* objectPrototype = prJsRealmObjectPrototype(realm);
    intlDefineClass(realm, data, intl, objectPrototype, {
        .id = IntlClass_Segmenter,
        .name = "Segmenter",
        .hostClass = &kSegmenterClass,
        .members = kSegmenterMembers,
        .memberCount = countOf(kSegmenterMembers),
        .construct = segmenterConstruct,
        .length = 0,
    });
    intlDefineClass(realm, data, intl, objectPrototype, {
        .id = IntlClass_Segments,
        .name = "Segments",
        .hostClass = &kSegmentsClass,
        .members = kSegmentsMembers,
        .memberCount = countOf(kSegmentsMembers),
    });
    PrJsObject* segments = prJsValueObject(data->prototypes[IntlClass_Segments]);
    PrJsObject* iterate = prJsObjectCreateFunction(realm, "[Symbol.iterator]", 0, segmentsIterator, nullptr);
    prJsObjectDefineSymbol(heap, segments, PrJsWellKnownSymbol_Iterator, prJsObjectValue(iterate),
        PrJsAttribute_Hidden);
    intlDefineClass(realm, data, intl, iteratorPrototype(realm), {
        .id = IntlClass_SegmentIterator,
        .name = "Segmenter String Iterator",
        .hostClass = &kSegmentIteratorClass,
        .members = kIteratorMembers,
        .memberCount = countOf(kIteratorMembers),
    });
    prJsObjectDefineSymbol(heap, prJsValueObject(data->prototypes[IntlClass_SegmentIterator]),
        PrJsWellKnownSymbol_ToStringTag, prJsString(heap, "Segmenter String Iterator"), PrJsAttribute_Configurable);
}

} // namespace pr_impl
