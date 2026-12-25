#include "dom/src/dom_top_layer.h"

#include "dom/src/dom_flat.h"
#include "dom/src/dom_hooks.h"

namespace pr_impl {

bool domTopLayerContains(const PrDomElement* element) {
    return element->document->topLayer.contains(element);
}

bool domInTopLayer(const PrDomElement* element) {
    const PrDomDocument* document = element->document;
    return document->topLayer.contains(element) && !document->topLayerRemovals.contains(element);
}

void domTopLayerAdd(PrDomElement* element) {
    PrDomDocument* document = element->document;
    document->topLayer.removeFirst(element);
    document->topLayerRemovals.removeFirst(element);
    document->topLayer.push(element);
    domNotifyTopLayerChanged(element);
}

void domTopLayerRequestRemoval(PrDomElement* element) {
    PrDomDocument* document = element->document;
    if (!domTopLayerContains(element) || document->topLayerRemovals.contains(element))
        return;
    document->topLayerRemovals.push(element);
    domNotifyTopLayerChanged(element);
}

void domTopLayerRemoveImmediately(PrDomElement* element) {
    PrDomDocument* document = element->document;
    if (!document->topLayer.removeFirst(element))
        return;
    document->topLayerRemovals.removeFirst(element);
    domNotifyTopLayerChanged(element);
}

const PrDomElement* PR_NULLABLE domModalBlocker(const PrDomDocument* document) {
    const RawArray<PrDomElement* PR_NONNULL>& layer = document->topLayer;
    for (uint32_t i = layer.count; i-- != 0;) {
        const PrDomElement* element = layer.data[i];
        if (domIsHtml(element, PrDomTag_Dialog) && element->state != nullptr && element->state->modal)
            return element;
    }
    return nullptr;
}

bool domBlockedBy(const PrDomElement* PR_NULLABLE blocker, const PrDomNode* node) {
    if (blocker == nullptr)
        return false;
    for (const PrDomNode* at = node; at != nullptr; at = domFlatParent(at)) {
        if (at == blocker)
            return false;
    }
    return true;
}

} // namespace pr_impl
