// Shadow parts (css_part.h)

#include "css/src/css_part.h"

#include "dom/src/dom_use.h"

namespace pr_impl {

bool cssParsePartMapping(PrStringView text, CssPartMapping* out) {
    size_t at = 0;
    auto spaces = [&] {
        while (at < text.size && prAsciiIsSpace(text.data[at]))
            ++at;
    };
    auto token = [&] {
        size_t start = at;
        while (at < text.size && !prAsciiIsSpace(text.data[at]) && text.data[at] != ':')
            ++at;
        return PrStringView{text.data + start, at - start};
    };
    spaces();
    PrStringView first = token();
    if (first.size == 0)
        return false;
    spaces();
    if (at == text.size) {
        *out = CssPartMapping{.inner = first, .outer = first};
        return true;
    }
    if (text.data[at] != ':')
        return false;
    ++at;
    spaces();
    PrStringView second = token();
    if (second.size == 0)
        return false;
    spaces();
    if (at != text.size)
        return false;
    *out = CssPartMapping{.inner = first, .outer = second};
    return true;
}

const PrDomShadowRoot* PR_NULLABLE cssPartShadowRoot(const PrDomElement* element) {
    const PrDomNode* root = domNodeRoot(element);
    const PrDomShadowRoot* shadow = domNodeShadowRoot(root);
    return shadow != nullptr && !domIsUseShadowRoot(root) ? shadow : nullptr;
}

} // namespace pr_impl
