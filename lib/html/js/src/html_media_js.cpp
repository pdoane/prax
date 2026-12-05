// Media in lib/js (html_media_js.h). A media element's error is the same MediaError while it is unchanged, which the
// element's wrapper keeps; each read of a range attribute is a new TimeRanges. Track lists and source buffer lists are
// parts of their owners, whose wrappers live as long as the owners' do.

#include "html/js/src/html_media_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/dom_js_binding.h"
#include "pr/dom_reflect_js.h"
#include "pr/float.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/webidl_js.h"
#include "pr/webidl_js_binding.h"

#include "html/js/src/html_elements_js.h"
#include "html/js/src/html_reflect_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal value of a media element's wrapper: its MediaError.
constexpr uint32_t kInternalError = kHtmlJsElementInternalCount;

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

PrJsValue text(PrJsCall* call, PrStringView value) {
    return prJsString(prJsRealmHeap(prJsCallRealm(call)), value);
}

bool typeError(PrJsCall* call, PrStringView message) {
    return prJsThrowError(prJsCallRealm(call), PrJsErrorKind_TypeError, message);
}

// A restricted double argument (webidl/#es-double), which throws a TypeError for a value that is not finite.
bool finiteArg(PrJsCall* call, PrJsValue value, double* out) {
    return webIdlJsToDouble(prJsCallRealm(call), value, true, out);
}

// ---------------------------------------------------------------------------------------------------------------------
// MediaError (html/#mediaerror) and TimeRanges (html/#timeranges), which hold copies of what they report

struct MediaErrorValue {
    PrHtmlMediaError code;
    PrRawString message;
};

constexpr PrJsHostClass kMediaErrorClass = {
    .name = "MediaError",
    .releaseFn = [](void* handle) {
        MediaErrorValue* error = static_cast<MediaErrorValue*>(handle);
        prRawStringReset(&error->message);
        prMemoryFree(error);
    },
};

MediaErrorValue* PR_NULLABLE thisError(PrJsCall* call) {
    return static_cast<MediaErrorValue*>(prJsCallThisHandle(call, &kMediaErrorClass));
}

bool errorCode(void* PR_NULLABLE, PrJsCall* call) {
    MediaErrorValue* error = thisError(call);
    return error != nullptr && prJsCallReturn(call, prJsNumber(error->code));
}

bool errorMessage(void* PR_NULLABLE, PrJsCall* call) {
    MediaErrorValue* error = thisError(call);
    return error != nullptr && prJsCallReturn(call, text(call, prRawStringView(&error->message)));
}

constexpr PrJsMember kMediaErrorMembers[] = {
    jsConstant("MEDIA_ERR_ABORTED", PrHtmlMediaError_Aborted),
    jsConstant("MEDIA_ERR_NETWORK", PrHtmlMediaError_Network),
    jsConstant("MEDIA_ERR_DECODE", PrHtmlMediaError_Decode),
    jsConstant("MEDIA_ERR_SRC_NOT_SUPPORTED", PrHtmlMediaError_SrcNotSupported),
    jsAttribute("code", errorCode),
    jsAttribute("message", errorMessage),
};

// The start and end of each range, in order.
struct TimeRangesValue {
    RawArray<PrMediaTimeRange> ranges;
};

constexpr PrJsHostClass kTimeRangesClass = {
    .name = "TimeRanges",
    .releaseFn = [](void* handle) {
        static_cast<TimeRangesValue*>(handle)->ranges.reset();
        prMemoryFree(handle);
    },
};

PrJsValue wrapRanges(PrJsRealm* realm, const PrMediaTimeRange* PR_NULLABLE ranges, uint32_t count) {
    TimeRangesValue* value = allocZeroed<TimeRangesValue>();
    for (uint32_t i = 0; i < count; ++i)
        value->ranges.push(ranges[i]);
    return prJsObjectValue(prJsWrap(realm, &kTimeRangesClass, value));
}

bool rangesLength(void* PR_NULLABLE, PrJsCall* call) {
    TimeRangesValue* ranges = static_cast<TimeRangesValue*>(prJsCallThisHandle(call, &kTimeRangesClass));
    return ranges != nullptr && prJsCallReturn(call, prJsNumber(ranges->ranges.count));
}

// start(index) and end(index), which throw IndexSizeError for an index past the last range.
template <bool End>
bool rangesBound(void* PR_NULLABLE, PrJsCall* call) {
    TimeRangesValue* ranges = static_cast<TimeRangesValue*>(prJsCallThisHandle(call, &kTimeRangesClass));
    uint32_t index = 0;
    if (ranges == nullptr || !prJsValueToUint32(prJsCallRealm(call), prJsCallArg(call, 0), &index))
        return false;
    if (index >= ranges->ranges.count)
        return prWebIdlJsThrow(prJsCallRealm(call), "IndexSizeError", "");
    const PrMediaTimeRange& range = ranges->ranges.data[index];
    return prJsCallReturn(call, prJsNumber(End ? range.end : range.start));
}

constexpr PrJsMember kTimeRangesMembers[] = {
    jsAttribute("length", rangesLength),
    jsOperation("start", 1, rangesBound<false>),
    jsOperation("end", 1, rangesBound<true>),
};

// ---------------------------------------------------------------------------------------------------------------------
// HTMLMediaElement (html/#htmlmediaelement)

PrHtmlMediaElement* PR_NULLABLE thisMedia(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    void* handle = prJsCallThisHandle(call, &realm->engine->elements[HtmlJsElement_Media]);
    return handle != nullptr ? prHtmlMediaElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// error (html/#dom-media-error): the same object while the element's error is unchanged.
bool mediaError(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    if (media == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrHtmlMediaError code = prHtmlMediaElementError(media);
    if (code == PrHtmlMediaError_None) {
        prJsWrapperSetInternal(wrapper, kInternalError, prJsUndefined());
        return prJsCallReturn(call, prJsNull());
    }
    PrJsValue held = prJsWrapperInternal(wrapper, kInternalError);
    MediaErrorValue* kept = static_cast<MediaErrorValue*>(prJsValueHandle(held, &kMediaErrorClass));
    if (kept != nullptr && kept->code == code)
        return prJsCallReturn(call, held);
    MediaErrorValue* error = allocZeroed<MediaErrorValue>();
    *error = {.code = code, .message = prRawStringCopy(prHtmlMediaElementErrorMessage(media))};
    PrJsValue value = prJsObjectValue(prJsWrap(prJsCallRealm(call), &kMediaErrorClass, error));
    prJsWrapperSetInternal(wrapper, kInternalError, value);
    return prJsCallReturn(call, value);
}

// buffered, played and seekable: a new TimeRanges at each read (html/#dom-media-buffered).
template <PrHtmlMediaRanges Which>
bool mediaRanges(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    if (media == nullptr)
        return false;
    uint32_t count = prHtmlMediaElementRanges(media, Which, nullptr, nullptr, 0);
    RawArray<double> starts = {};
    RawArray<double> ends = {};
    starts.resize(count);
    ends.resize(count);
    prHtmlMediaElementRanges(media, Which, starts.data, ends.data, count);
    RawArray<PrMediaTimeRange> ranges = {};
    for (uint32_t i = 0; i < count; ++i)
        ranges.push({.start = starts.data[i], .end = ends.data[i]});
    PrJsValue value = wrapRanges(prJsCallRealm(call), ranges.data, ranges.count);
    starts.reset();
    ends.reset();
    ranges.reset();
    return prJsCallReturn(call, value);
}

template <typename T, T (*Get)(const PrHtmlMediaElement*)>
bool mediaNumber(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    return media != nullptr && prJsCallReturn(call, prJsNumber(double(Get(media))));
}

template <bool (*Get)(const PrHtmlMediaElement*)>
bool mediaFlag(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    return media != nullptr && prJsCallReturn(call, prJsBool(Get(media)));
}

template <void (*Set)(PrHtmlMediaElement*, bool)>
bool setMediaFlag(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    if (media == nullptr)
        return false;
    Set(media, prJsValueToBoolean(prJsCallArg(call, 0)));
    return true;
}

// The readers that take the element to be changeable, as they may update it first.
bool mediaCurrentTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    return media != nullptr && prJsCallReturn(call, prJsNumber(prHtmlMediaElementCurrentTime(media)));
}

bool mediaEnded(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    return media != nullptr && prJsCallReturn(call, prJsBool(prHtmlMediaElementEnded(media)));
}

bool setMediaCurrentTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    double seconds = 0;
    if (media == nullptr || !finiteArg(call, prJsCallArg(call, 0), &seconds))
        return false;
    prHtmlMediaElementSetCurrentTime(media, seconds);
    return true;
}

bool setMediaDefaultPlaybackRate(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    double rate = 0;
    if (media == nullptr || !finiteArg(call, prJsCallArg(call, 0), &rate))
        return false;
    prHtmlMediaElementSetDefaultPlaybackRate(media, rate);
    return true;
}

// playbackRate's setter, which throws NotSupportedError for a rate that the element cannot play at, and volume's, which
// throws IndexSizeError for a volume outside 0 to 1.
template <PrStatus (*Set)(PrHtmlMediaElement*, double)>
bool setMediaChecked(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    double value = 0;
    if (media == nullptr || !finiteArg(call, prJsCallArg(call, 0), &value))
        return false;
    if (Set(media, value) == PrStatus_Ok)
        return true;
    bool rate = Set == prHtmlMediaElementSetPlaybackRate;
    return prWebIdlJsThrow(prJsCallRealm(call), rate ? "NotSupportedError" : "IndexSizeError", "");
}

bool mediaCurrentSrc(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    return media != nullptr && prJsCallReturn(call, text(call, prHtmlMediaElementCurrentSrc(media)));
}

bool mediaLoad(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    if (media == nullptr)
        return false;
    prHtmlMediaElementLoad(media);
    return true;
}

bool mediaPause(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    if (media == nullptr)
        return false;
    prHtmlMediaElementPause(media);
    return true;
}

// canPlayType(type) (html/#dom-navigator-canplaytype).
bool mediaCanPlayType(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    PrStringView type = {};
    if (media == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &type))
        return false;
    constexpr PrStringView kAnswers[] = {"", "maybe", "probably"};
    return prJsCallReturn(call, text(call, kAnswers[prHtmlMediaElementCanPlayType(media, type)]));
}

bool mediaFastSeek(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    double seconds = 0;
    if (media == nullptr || !finiteArg(call, prJsCallArg(call, 0), &seconds))
        return false;
    prHtmlMediaElementFastSeek(media, seconds);
    return true;
}

// getStartDate() (html/#dom-media-getstartdate): the timeline has no date that it starts at, which is NaN.
bool mediaStartDate(void* PR_NULLABLE context, PrJsCall* call) {
    if (thisMedia(context, call) == nullptr)
        return false;
    return prJsCallReturn(call, prJsObjectValue(prJsObjectCreateDate(prJsCallRealm(call), kPrF64Nan)));
}

// play() (html/#dom-media-play), whose promise settles as the element starts playing or fails to.
bool mediaPlay(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    if (media == nullptr)
        return false;
    PrJsObject* promise = prJsObjectCreatePromise(prJsCallRealm(call));
    PrHtmlPromise play = htmlJsPromise(realmOf(context), promise);
    prHtmlMediaElementPlay(media, &play);
    return prJsCallReturn(call, prJsObjectValue(promise));
}

// textTracks, audioTracks and videoTracks ([SameObject]), the element's parts.
template <PrHtmlTrackKind Kind>
bool mediaTracks(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    if (media == nullptr)
        return false;
    PrHtmlTrackList* list = prHtmlMediaElementTracks(media, Kind);
    return prJsCallReturn(call,
        prJsObjectValue(prDomJsWrap(htmlJsThisRealm(call)->dom, prHtmlTrackListAsEventTarget(list))));
}

// The keywords of preload, whose missing and invalid values are auto (html/#attr-media-preload).
constexpr PrStringView kPreloadStates[] = {"none", "metadata", "auto"};
constexpr JsReflectedKeywords kPreloadKeywords = {kPreloadStates, 3, "auto", "auto"};
constexpr PrStringView kLoadingStates[] = {"lazy", "eager"};
constexpr JsReflectedKeywords kLoadingKeywords = {kLoadingStates, 2, "eager", "eager"};

constexpr PrJsMember kMediaMembers[] = {
    jsConstant("NETWORK_EMPTY", PrHtmlMediaNetworkState_Empty),
    jsConstant("NETWORK_IDLE", PrHtmlMediaNetworkState_Idle),
    jsConstant("NETWORK_LOADING", PrHtmlMediaNetworkState_Loading),
    jsConstant("NETWORK_NO_SOURCE", PrHtmlMediaNetworkState_NoSource),
    jsConstant("HAVE_NOTHING", PrHtmlMediaReadyState_HaveNothing),
    jsConstant("HAVE_METADATA", PrHtmlMediaReadyState_HaveMetadata),
    jsConstant("HAVE_CURRENT_DATA", PrHtmlMediaReadyState_HaveCurrentData),
    jsConstant("HAVE_FUTURE_DATA", PrHtmlMediaReadyState_HaveFutureData),
    jsConstant("HAVE_ENOUGH_DATA", PrHtmlMediaReadyState_HaveEnoughData),
    jsAttribute("error", mediaError),
    htmlJsReflectUrlMember<"src", "src">(),
    jsAttribute("currentSrc", mediaCurrentSrc),
    jsReflectNullableEnumeratedMember<"crossOrigin", "crossorigin", &kJsCorsSettings>(),
    jsAttribute("networkState", mediaNumber<PrHtmlMediaNetworkState, prHtmlMediaElementNetworkState>),
    jsReflectEnumeratedMember<"preload", "preload", &kPreloadKeywords>(),
    jsAttribute("buffered", mediaRanges<PrHtmlMediaRanges_Buffered>),
    jsOperation("load", 0, mediaLoad),
    jsOperation("canPlayType", 1, mediaCanPlayType),
    jsAttribute("readyState", mediaNumber<PrHtmlMediaReadyState, prHtmlMediaElementReadyState>),
    jsAttribute("seeking", mediaFlag<prHtmlMediaElementSeeking>),
    jsAttribute("currentTime", mediaCurrentTime, setMediaCurrentTime),
    jsOperation("fastSeek", 1, mediaFastSeek),
    jsAttribute("duration", mediaNumber<double, prHtmlMediaElementDuration>),
    jsOperation("getStartDate", 0, mediaStartDate),
    jsAttribute("paused", mediaFlag<prHtmlMediaElementPaused>),
    jsAttribute("defaultPlaybackRate", mediaNumber<double, prHtmlMediaElementDefaultPlaybackRate>,
        setMediaDefaultPlaybackRate),
    jsAttribute("playbackRate", mediaNumber<double, prHtmlMediaElementPlaybackRate>,
        setMediaChecked<prHtmlMediaElementSetPlaybackRate>),
    jsAttribute("preservesPitch", mediaFlag<prHtmlMediaElementPreservesPitch>,
        setMediaFlag<prHtmlMediaElementSetPreservesPitch>),
    jsAttribute("played", mediaRanges<PrHtmlMediaRanges_Played>),
    jsAttribute("seekable", mediaRanges<PrHtmlMediaRanges_Seekable>),
    jsAttribute("ended", mediaEnded),
    jsReflectBoolMember<"autoplay", "autoplay">(),
    jsReflectBoolMember<"loop", "loop">(),
    jsOperation("play", 0, mediaPlay),
    jsOperation("pause", 0, mediaPause),
    jsReflectBoolMember<"controls", "controls">(),
    jsAttribute("volume", mediaNumber<double, prHtmlMediaElementVolume>, setMediaChecked<prHtmlMediaElementSetVolume>),
    jsAttribute("muted", mediaFlag<prHtmlMediaElementMuted>, setMediaFlag<prHtmlMediaElementSetMuted>),
    jsReflectBoolMember<"defaultMuted", "muted">(),
    jsReflectEnumeratedMember<"loading", "loading", &kLoadingKeywords>(),
    jsAttribute("textTracks", mediaTracks<PrHtmlTrackKind_Text>),
    jsAttribute("audioTracks", mediaTracks<PrHtmlTrackKind_Audio>),
    jsAttribute("videoTracks", mediaTracks<PrHtmlTrackKind_Video>),
};

// videoWidth and videoHeight (html/#dom-video-videowidth).
template <uint32_t (*Get)(const PrHtmlMediaElement*)>
bool videoSize(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaElement* media = thisMedia(context, call);
    return media != nullptr && prJsCallReturn(call, prJsNumber(Get(media)));
}

constexpr PrJsMember kVideoMembers[] = {
    htmlJsReflectIntegerMember<"width", "width", PrHtmlReflectedInteger_Unsigned, 0>(),
    htmlJsReflectIntegerMember<"height", "height", PrHtmlReflectedInteger_Unsigned, 0>(),
    jsAttribute("videoWidth", videoSize<prHtmlMediaElementVideoWidth>),
    jsAttribute("videoHeight", videoSize<prHtmlMediaElementVideoHeight>),
    htmlJsReflectUrlMember<"poster", "poster">(),
    jsReflectBoolMember<"playsInline", "playsinline">(),
};

// Audio(src) (html/#dom-audio), a legacy factory function whose prototype is HTMLAudioElement's.
bool audioFactory(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(call, "Audio must be called with new");
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    if (window == nullptr)
        return typeError(call, "Audio needs a window");
    PrJsValue src = prJsCallArg(call, 0);
    PrStringView url = {nullptr, 0};
    if (!prJsValueIsUndefined(src) && !prJsValueToString(jsRealm, src, &url))
        return false;
    PrHtmlMediaElement* audio = prHtmlMediaElementCreateAudio(prHtmlWindowDocument(window), url);
    PrJsObject* wrapper = prDomJsWrap(realm->dom, prHtmlMediaElementAsEventTarget(audio));
    prDomNodeRelease(prHtmlMediaElementAsNode(audio));
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// ---------------------------------------------------------------------------------------------------------------------
// TextTrackList, AudioTrackList and VideoTrackList (html/#texttracklist and the others)

PrHtmlTrackList* PR_NULLABLE thisTrackList(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = prJsCallThisHandle(call, &kDomJsEventTargetClass);
    PrHtmlTrackList* list = handle != nullptr ? prHtmlTrackListQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (handle != nullptr && list == nullptr)
        typeError(call, "Illegal invocation");
    return list;
}

bool trackListLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTrackList* list = thisTrackList(context, call);
    return list != nullptr && prJsCallReturn(call, prJsNumber(prHtmlTrackListLength(list)));
}

// getTrackById(id): no list holds tracks with ids yet, so the answer is null.
bool trackListGetTrackById(void* PR_NULLABLE context, PrJsCall* call) {
    PrStringView id = {};
    if (thisTrackList(context, call) == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &id))
        return false;
    return prJsCallReturn(call, prJsNull());
}

bool trackListSelectedIndex(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlTrackList* list = thisTrackList(context, call);
    return list != nullptr && prJsCallReturn(call, prJsNumber(prHtmlTrackListSelectedIndex(list)));
}

constexpr PrJsMember kTrackListMembers[] = {
    jsAttribute("length", trackListLength),
    jsOperation("getTrackById", 1, trackListGetTrackById),
};

constexpr PrJsMember kVideoTrackListMembers[] = {
    jsAttribute("length", trackListLength),
    jsOperation("getTrackById", 1, trackListGetTrackById),
    jsAttribute("selectedIndex", trackListSelectedIndex),
};

// ---------------------------------------------------------------------------------------------------------------------
// MediaSource, SourceBuffer and SourceBufferList (media-source-2/)

// Throws the exception that a status of the media source API stands for (pr/html_media_source.h).
bool sourceStatus(PrJsCall* call, PrStatus status) {
    PrJsRealm* realm = prJsCallRealm(call);
    switch (status) {
        case PrStatus_Ok: return true;
        case PrStatus_OutOfRange: return typeError(call, "The value is out of range");
        case PrStatus_NotSupported: return prWebIdlJsThrow(realm, "NotSupportedError", "");
        case PrStatus_Limit: return prWebIdlJsThrow(realm, "QuotaExceededError", "");
        case PrStatus_NotFound: return prWebIdlJsThrow(realm, "NotFoundError", "");
        default: return prWebIdlJsThrow(realm, "InvalidStateError", "");
    }
}

PrHtmlMediaSource* PR_NULLABLE thisSource(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realmOf(context)->engine->classes[HtmlJsClass_MediaSource]);
    return handle != nullptr ? prHtmlMediaSourceQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

PrHtmlSourceBuffer* PR_NULLABLE thisBuffer(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realmOf(context)->engine->classes[HtmlJsClass_SourceBuffer]);
    return handle != nullptr ? prHtmlSourceBufferQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

PrJsValue wrapTarget(void* PR_NULLABLE context, PrDomEventTarget* target) {
    return prJsObjectValue(prDomJsWrap(realmOf(context)->dom, target));
}

// MediaSource() (media-source-2/#dom-mediasource-constructor).
bool sourceConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    if (!prJsCallIsConstruct(call))
        return typeError(call, "MediaSource must be called with new");
    PrHtmlWindow* window = htmlJsRealmWindow(realmOf(context));
    if (window == nullptr)
        return typeError(call, "MediaSource needs a window");
    PrHtmlMediaSource* source = prHtmlMediaSourceCreate(window);
    PrJsValue value = wrapTarget(context, prHtmlMediaSourceAsEventTarget(source));
    prDomEventTargetRelease(prHtmlMediaSourceAsEventTarget(source));
    return prJsCallReturn(call, value);
}

// MediaSource.isTypeSupported(type) (media-source-2/#dom-mediasource-istypesupported).
bool sourceIsTypeSupported(void* PR_NULLABLE context, PrJsCall* call) {
    PrStringView type = {};
    if (!prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &type))
        return false;
    PrHtmlWindow* window = htmlJsRealmWindow(realmOf(context));
    return prJsCallReturn(call, prJsBool(window != nullptr && prHtmlMediaSourceIsTypeSupported(window, type)));
}

// MediaSource.canConstructInDedicatedWorker: the engine runs no workers.
bool sourceCanConstructInWorker(void* PR_NULLABLE, PrJsCall* call) {
    return prJsCallReturn(call, prJsBool(false));
}

template <PrHtmlSourceBufferList* (*Get)(PrHtmlMediaSource*)>
bool sourceList(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    return source != nullptr &&
        prJsCallReturn(call, wrapTarget(context, prHtmlSourceBufferListAsEventTarget(Get(source))));
}

bool sourceReadyState(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    constexpr PrStringView kStates[] = {"closed", "open", "ended"};
    return source != nullptr && prJsCallReturn(call, text(call, kStates[prHtmlMediaSourceReadyState(source)]));
}

bool sourceDuration(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    return source != nullptr && prJsCallReturn(call, prJsNumber(prHtmlMediaSourceDuration(source)));
}

bool setSourceDuration(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    double duration = 0;
    if (source == nullptr || !webIdlJsToDouble(prJsCallRealm(call), prJsCallArg(call, 0), false, &duration))
        return false;
    return sourceStatus(call, prHtmlMediaSourceSetDuration(source, duration));
}

bool sourceAddSourceBuffer(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    PrStringView type = {};
    if (source == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &type))
        return false;
    PrHtmlSourceBuffer* buffer = nullptr;
    PrStatus status = prHtmlMediaSourceAddSourceBuffer(source, type, &buffer);
    if (status != PrStatus_Ok)
        return sourceStatus(call, status);
    PrJsValue value = wrapTarget(context, prHtmlSourceBufferAsEventTarget(buffer));
    prDomEventTargetRelease(prHtmlSourceBufferAsEventTarget(buffer));
    return prJsCallReturn(call, value);
}

bool sourceRemoveSourceBuffer(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    if (source == nullptr)
        return false;
    void* handle = prJsValueHandle(prJsCallArg(call, 0), &realmOf(context)->engine->classes[HtmlJsClass_SourceBuffer]);
    PrHtmlSourceBuffer* buffer = handle != nullptr ? prHtmlSourceBufferQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (buffer == nullptr)
        return typeError(call, "The argument is not a SourceBuffer");
    return sourceStatus(call, prHtmlMediaSourceRemoveSourceBuffer(source, buffer));
}

// endOfStream(error), of an EndOfStreamError (media-source-2/#dom-endofstreamerror).
bool sourceEndOfStream(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    if (source == nullptr)
        return false;
    PrHtmlEndOfStreamError error = PrHtmlEndOfStreamError_None;
    PrJsValue value = prJsCallArg(call, 0);
    if (!prJsValueIsUndefined(value)) {
        PrStringView name = {};
        if (!prJsValueToString(prJsCallRealm(call), value, &name))
            return false;
        if (name == "network")
            error = PrHtmlEndOfStreamError_Network;
        else if (name == "decode")
            error = PrHtmlEndOfStreamError_Decode;
        else
            return typeError(call, "The value is not an EndOfStreamError");
    }
    return sourceStatus(call, prHtmlMediaSourceEndOfStream(source, error));
}

bool sourceSetLiveSeekableRange(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    double start = 0;
    double end = 0;
    if (source == nullptr || !finiteArg(call, prJsCallArg(call, 0), &start) || !finiteArg(call, prJsCallArg(call, 1), &end))
        return false;
    return sourceStatus(call, prHtmlMediaSourceSetLiveSeekableRange(source, start, end));
}

bool sourceClearLiveSeekableRange(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMediaSource* source = thisSource(context, call);
    return source != nullptr && sourceStatus(call, prHtmlMediaSourceClearLiveSeekableRange(source));
}

constexpr PrJsMember kSourceMembers[] = {
    jsStaticOperation("isTypeSupported", 1, sourceIsTypeSupported),
    jsStaticAttribute("canConstructInDedicatedWorker", sourceCanConstructInWorker),
    jsAttribute("sourceBuffers", sourceList<prHtmlMediaSourceSourceBuffers>),
    jsAttribute("activeSourceBuffers", sourceList<prHtmlMediaSourceActiveSourceBuffers>),
    jsAttribute("readyState", sourceReadyState),
    jsAttribute("duration", sourceDuration, setSourceDuration),
    jsOperation("addSourceBuffer", 1, sourceAddSourceBuffer),
    jsOperation("removeSourceBuffer", 1, sourceRemoveSourceBuffer),
    jsOperation("endOfStream", 0, sourceEndOfStream),
    jsOperation("setLiveSeekableRange", 2, sourceSetLiveSeekableRange),
    jsOperation("clearLiveSeekableRange", 0, sourceClearLiveSeekableRange),
};

bool bufferMode(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    if (buffer == nullptr)
        return false;
    return prJsCallReturn(call, text(call, prHtmlSourceBufferMode(buffer) == PrMediaAppendMode_Sequence ? "sequence" :
        "segments"));
}

// A value that names no AppendMode is ignored, as an enumeration attribute's setter ignores it
// (webidl/#es-enumeration).
bool setBufferMode(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    PrStringView name = {};
    if (buffer == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &name))
        return false;
    if (name != "segments" && name != "sequence")
        return true;
    PrMediaAppendMode mode = name == "sequence" ? PrMediaAppendMode_Sequence : PrMediaAppendMode_Segments;
    return sourceStatus(call, prHtmlSourceBufferSetMode(buffer, mode));
}

bool bufferUpdating(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    return buffer != nullptr && prJsCallReturn(call, prJsBool(prHtmlSourceBufferIsUpdating(buffer)));
}

bool bufferBuffered(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    if (buffer == nullptr)
        return false;
    uint32_t count = 0;
    PrStatus status = prHtmlSourceBufferBuffered(buffer, nullptr, 0, &count);
    if (status != PrStatus_Ok)
        return sourceStatus(call, status);
    RawArray<PrMediaTimeRange> ranges = {};
    ranges.resize(count);
    prHtmlSourceBufferBuffered(buffer, ranges.data, count, &count);
    PrJsValue value = wrapRanges(prJsCallRealm(call), ranges.data, count);
    ranges.reset();
    return prJsCallReturn(call, value);
}

template <double (*Get)(const PrHtmlSourceBuffer*)>
bool bufferTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    return buffer != nullptr && prJsCallReturn(call, prJsNumber(Get(buffer)));
}

// timestampOffset's and appendWindowStart's setters, of doubles, and appendWindowEnd's, of an unrestricted double.
template <PrStatus (*Set)(PrHtmlSourceBuffer*, double), bool Restricted>
bool setBufferTime(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    double value = 0;
    if (buffer == nullptr || !webIdlJsToDouble(prJsCallRealm(call), prJsCallArg(call, 0), Restricted, &value))
        return false;
    return sourceStatus(call, Set(buffer, value));
}

// appendBuffer(data), of a BufferSource.
bool bufferAppendBuffer(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    if (buffer == nullptr)
        return false;
    PrByteView bytes = {};
    if (!prJsValueBytes(prJsCallArg(call, 0), false, &bytes))
        return typeError(call, "The argument is not a BufferSource");
    return sourceStatus(call, prHtmlSourceBufferAppendBuffer(buffer, bytes));
}

bool bufferAbort(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    return buffer != nullptr && sourceStatus(call, prHtmlSourceBufferAbort(buffer));
}

// remove(start, end), whose end is an unrestricted double.
bool bufferRemove(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    double start = 0;
    double end = 0;
    if (buffer == nullptr || !finiteArg(call, prJsCallArg(call, 0), &start) ||
            !webIdlJsToDouble(prJsCallRealm(call), prJsCallArg(call, 1), false, &end))
        return false;
    return sourceStatus(call, prHtmlSourceBufferRemove(buffer, start, end));
}

bool bufferChangeType(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBuffer* buffer = thisBuffer(context, call);
    PrStringView type = {};
    if (buffer == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &type))
        return false;
    return sourceStatus(call, prHtmlSourceBufferChangeType(buffer, type));
}

constexpr PrJsMember kBufferMembers[] = {
    jsAttribute("mode", bufferMode, setBufferMode),
    jsAttribute("updating", bufferUpdating),
    jsAttribute("buffered", bufferBuffered),
    jsAttribute("timestampOffset", bufferTime<prHtmlSourceBufferTimestampOffset>,
        setBufferTime<prHtmlSourceBufferSetTimestampOffset, true>),
    jsAttribute("appendWindowStart", bufferTime<prHtmlSourceBufferAppendWindowStart>,
        setBufferTime<prHtmlSourceBufferSetAppendWindowStart, true>),
    jsAttribute("appendWindowEnd", bufferTime<prHtmlSourceBufferAppendWindowEnd>,
        setBufferTime<prHtmlSourceBufferSetAppendWindowEnd, false>),
    jsOperation("appendBuffer", 1, bufferAppendBuffer),
    jsOperation("abort", 0, bufferAbort),
    jsOperation("remove", 2, bufferRemove),
    jsOperation("changeType", 1, bufferChangeType),
};

PrHtmlSourceBufferList* PR_NULLABLE thisBufferList(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realmOf(context)->engine->classes[HtmlJsClass_SourceBufferList]);
    return handle != nullptr ? prHtmlSourceBufferListQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

bool bufferListLength(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlSourceBufferList* list = thisBufferList(context, call);
    return list != nullptr && prJsCallReturn(call, prJsNumber(prHtmlSourceBufferListLength(list)));
}

// The list's indexed properties, its buffers, in the realm's binding.
bool bufferListIndex(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* out) {
    PrHtmlSourceBufferList* list = prHtmlSourceBufferListQuery(static_cast<PrDomEventTarget*>(handle));
    if (index >= prHtmlSourceBufferListLength(list))
        return false;
    HtmlJsRealm* owner = htmlJsRealmOf(realm);
    PrHtmlSourceBuffer* buffer = prHtmlSourceBufferListItem(list, index);
    *out = prJsObjectValue(prDomJsWrap(owner->dom, prHtmlSourceBufferAsEventTarget(buffer)));
    return true;
}

constexpr PrJsMember kBufferListMembers[] = {jsAttribute("length", bufferListLength)};

} // namespace

HtmlJsElement htmlJsMediaElementInterface(PrDomElement* element) {
    switch (prDomElementTag(element)) {
        case PrDomTag_Audio: return HtmlJsElement_Audio;
        case PrDomTag_Video: return HtmlJsElement_Video;
        default: return HtmlJsElement_Count;
    }
}

const PrJsHostClass* PR_NULLABLE htmlJsMediaTargetClass(HtmlJsEngine* engine, PrDomEventTarget* target) {
    if (PrHtmlTrackList* list = prHtmlTrackListQuery(target)) {
        switch (prHtmlTrackListKind(list)) {
            case PrHtmlTrackKind_Audio: return &engine->classes[HtmlJsClass_AudioTrackList];
            case PrHtmlTrackKind_Video: return &engine->classes[HtmlJsClass_VideoTrackList];
            default: return &engine->classes[HtmlJsClass_TextTrackList];
        }
    }
    if (prHtmlMediaSourceQuery(target) != nullptr)
        return &engine->classes[HtmlJsClass_MediaSource];
    if (prHtmlSourceBufferQuery(target) != nullptr)
        return &engine->classes[HtmlJsClass_SourceBuffer];
    if (prHtmlSourceBufferListQuery(target) != nullptr)
        return &engine->classes[HtmlJsClass_SourceBufferList];
    return nullptr;
}

void htmlJsMediaClasses(HtmlJsEngine* engine) {
    const PrJsHostClass* htmlElement = &engine->classes[HtmlJsClass_Element];
    PrJsHostClass* media = &engine->elements[HtmlJsElement_Media];
    *media = jsDerivedClass(*htmlElement, htmlElement, "HTMLMediaElement");
    struct Derived {
        HtmlJsElement kind;
        PrStringView name;
    };
    const Derived derived[] = {{HtmlJsElement_Audio, "HTMLAudioElement"}, {HtmlJsElement_Video, "HTMLVideoElement"}};
    for (const Derived& element : derived)
        engine->elements[element.kind] = jsDerivedClass(*htmlElement, media, element.name);
    const PrJsHostClass* eventTarget = &kDomJsEventTargetClass;
    struct Target {
        HtmlJsClass kind;
        PrStringView name;
    };
    const Target targets[] = {
        {HtmlJsClass_TextTrackList, "TextTrackList"}, {HtmlJsClass_AudioTrackList, "AudioTrackList"},
        {HtmlJsClass_VideoTrackList, "VideoTrackList"}, {HtmlJsClass_MediaSource, "MediaSource"},
        {HtmlJsClass_SourceBuffer, "SourceBuffer"}, {HtmlJsClass_SourceBufferList, "SourceBufferList"},
    };
    for (const Target& target : targets)
        engine->classes[target.kind] = jsDerivedClass(*eventTarget, eventTarget, target.name);
    engine->classes[HtmlJsClass_SourceBufferList].indexFn = bufferListIndex;
}

void htmlJsDefineMedia(HtmlJsRealm* realm) {
    PrJsRealm* jsRealm = realm->realm;
    HtmlJsEngine* engine = realm->engine;
    const PrJsClassDesc classes[] = {
        {
            .name = "HTMLMediaElement",
            .parent = "HTMLElement",
            .hostClass = &engine->elements[HtmlJsElement_Media],
            .members = kMediaMembers,
            .memberCount = countOf(kMediaMembers),
        },
        {.name = "HTMLAudioElement", .parent = "HTMLMediaElement", .hostClass = &engine->elements[HtmlJsElement_Audio]},
        {
            .name = "HTMLVideoElement",
            .parent = "HTMLMediaElement",
            .hostClass = &engine->elements[HtmlJsElement_Video],
            .members = kVideoMembers,
            .memberCount = countOf(kVideoMembers),
        },
        {
            .name = "MediaError",
            .hostClass = &kMediaErrorClass,
            .members = kMediaErrorMembers,
            .memberCount = countOf(kMediaErrorMembers),
        },
        {
            .name = "TimeRanges",
            .hostClass = &kTimeRangesClass,
            .members = kTimeRangesMembers,
            .memberCount = countOf(kTimeRangesMembers),
        },
        {
            .name = "TextTrackList",
            .parent = "EventTarget",
            .hostClass = &engine->classes[HtmlJsClass_TextTrackList],
            .members = kTrackListMembers,
            .memberCount = countOf(kTrackListMembers),
        },
        {
            .name = "AudioTrackList",
            .parent = "EventTarget",
            .hostClass = &engine->classes[HtmlJsClass_AudioTrackList],
            .members = kTrackListMembers,
            .memberCount = countOf(kTrackListMembers),
        },
        {
            .name = "VideoTrackList",
            .parent = "EventTarget",
            .hostClass = &engine->classes[HtmlJsClass_VideoTrackList],
            .members = kVideoTrackListMembers,
            .memberCount = countOf(kVideoTrackListMembers),
        },
        {
            .name = "MediaSource",
            .parent = "EventTarget",
            .hostClass = &engine->classes[HtmlJsClass_MediaSource],
            .constructor = sourceConstruct,
            .members = kSourceMembers,
            .memberCount = countOf(kSourceMembers),
        },
        {
            .name = "SourceBuffer",
            .parent = "EventTarget",
            .hostClass = &engine->classes[HtmlJsClass_SourceBuffer],
            .members = kBufferMembers,
            .memberCount = countOf(kBufferMembers),
        },
        {
            .name = "SourceBufferList",
            .parent = "EventTarget",
            .hostClass = &engine->classes[HtmlJsClass_SourceBufferList],
            .members = kBufferListMembers,
            .memberCount = countOf(kBufferListMembers),
        },
    };
    for (const PrJsClassDesc& desc : classes)
        prJsRealmDefineClass(jsRealm, &desc, realm);
    const PrDomEventHandler trackListHandlers[] = {
        PrDomEventHandler_onchange,
        PrDomEventHandler_onaddtrack,
        PrDomEventHandler_onremovetrack,
    };
    const PrStringView trackLists[] = {"TextTrackList", "AudioTrackList", "VideoTrackList"};
    for (PrStringView name : trackLists)
        prDomJsDefineEventHandlers(realm->dom, name, trackListHandlers, countOf(trackListHandlers));
    const PrDomEventHandler sourceHandlers[] = {
        PrDomEventHandler_onsourceopen,
        PrDomEventHandler_onsourceended,
        PrDomEventHandler_onsourceclose,
    };
    prDomJsDefineEventHandlers(realm->dom, "MediaSource", sourceHandlers, countOf(sourceHandlers));
    const PrDomEventHandler bufferHandlers[] = {
        PrDomEventHandler_onupdatestart,
        PrDomEventHandler_onupdate,
        PrDomEventHandler_onupdateend,
        PrDomEventHandler_onerror,
        PrDomEventHandler_onabort,
    };
    prDomJsDefineEventHandlers(realm->dom, "SourceBuffer", bufferHandlers, countOf(bufferHandlers));
    const PrDomEventHandler listHandlers[] = {
        PrDomEventHandler_onaddsourcebuffer,
        PrDomEventHandler_onremovesourcebuffer,
    };
    prDomJsDefineEventHandlers(realm->dom, "SourceBufferList", listHandlers, countOf(listHandlers));
    prJsRealmDefineLegacyFactory(jsRealm, "HTMLAudioElement", "Audio", 0, audioFactory, realm);
}

PrHtmlMediaSource* PR_NULLABLE htmlJsMediaSourceFromValue(HtmlJsEngine* engine, PrJsValue value) {
    void* handle = prJsValueHandle(value, &engine->classes[HtmlJsClass_MediaSource]);
    return handle != nullptr ? prHtmlMediaSourceQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
