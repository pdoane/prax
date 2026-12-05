// Media in lib/js: HTMLMediaElement, HTMLAudioElement and HTMLVideoElement, MediaError, TimeRanges, the track lists,
// and Media Source Extensions' MediaSource, SourceBuffer and SourceBufferList.
//
// html - https://html.spec.whatwg.org/multipage/media.html
// media-source-2 - https://w3c.github.io/media-source/

#pragma once

#include "pr/html_media_source.h"

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The number of media's element interfaces, of HtmlJsElement's kinds.
constexpr uint32_t kHtmlJsMediaInterfaceCount = 3;

// The interface of a media element, or HtmlJsElement_Count for an element of another tag.
HtmlJsElement htmlJsMediaElementInterface(PrDomElement* element);

// The class of a media target's wrapper, a track list's or a media source's, or null for another target.
const PrJsHostClass* PR_NULLABLE htmlJsMediaTargetClass(HtmlJsEngine* engine, PrDomEventTarget* target);

// Makes the engine's classes of media, after its element classes.
void htmlJsMediaClasses(HtmlJsEngine* engine);

// Defines media's interfaces in a window's realm, after HTMLElement.
void htmlJsDefineMedia(HtmlJsRealm* realm);

// The media source that a value is the wrapper of, or null for any other value.
PrHtmlMediaSource* PR_NULLABLE htmlJsMediaSourceFromValue(HtmlJsEngine* engine, PrJsValue value);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
