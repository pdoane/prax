// Messaging in lib/js: MessageEvent, MessageChannel and MessagePort, and the window's postMessage and structuredClone,
// whose messages are serialized with the ports that they transfer.
//
// html - https://html.spec.whatwg.org/multipage/web-messaging.html

#pragma once

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Completes the engine's classes of MessagePort and MessageEvent, which the engine derives from the DOM's: a port's
// wrapper lives by its entangled pair, and a port is transferable.
void htmlJsMessageClasses(HtmlJsEngine* engine);

// Defines the interfaces of messaging in a window's realm, and the window's postMessage and structuredClone.
void htmlJsDefineMessaging(HtmlJsRealm* realm);

// postMessage() on `window` (html/#dom-window-postmessage), which script of another origin may call, from the window of
// the call's incumbent realm. Writes the call's result.
bool htmlJsWindowPostMessage(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
