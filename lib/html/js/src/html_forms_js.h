// Forms in lib/js: the interfaces of form-associated elements, select and option, their collections, FormData, and the
// events of forms.
//
// html - https://html.spec.whatwg.org/multipage/forms.html
// xhr - https://xhr.spec.whatwg.org/

#pragma once

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The number of the forms' element interfaces, of HtmlJsElement's kinds.
constexpr uint32_t kHtmlJsFormInterfaceCount = 13;

// The interface of a form's element (html/#forms), or HtmlJsElement_Count for an element of another tag.
HtmlJsElement htmlJsFormElementInterface(PrDomElement* element);

// Makes the engine's classes of the forms' elements, collections and events, after its element classes.
void htmlJsFormClasses(HtmlJsEngine* engine);

// Defines the forms' interfaces in a window's realm, after HTMLElement.
void htmlJsDefineForms(HtmlJsRealm* realm);

// The body of a FormData that a request or a beacon extracts (PrFetchJsDesc::formData): its multipart/form-data
// encoding and the type that names its boundary. Returns false for a value that is no FormData.
bool htmlJsFormDataBody(void* PR_NULLABLE context, PrJsValue value, PrRawString* bytes, PrRawString* type);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
