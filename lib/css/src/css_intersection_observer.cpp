// IntersectionObserver: the intersections of observed elements with a root, computed by the rendering update and
// delivered by a task.
//
// intersection-observer - https://w3c.github.io/IntersectionObserver/

#include "pr/css_intersection_observer.h"
#include "css/src/css_intersection_observer.h"

#include "pr/alloc.h"
#include "pr/css_view.h"
#include "pr/float.h"
#include "pr/layout_query.h"
#include "pr/layout_tree.h"
#include "pr/text_buffer.h"

#include "css/src/css_presentation.h"
#include "css/src/css_presentation_hooks.h"
#include "css/src/css_root.h"
#include "css/src/css_serialize.h"
#include "css/src/css_syntax.h"
#include "css/src/css_unit.h"
#include "css/src/css_view.h"
#include "dom/src/dom_flat.h"
#include "dom/src/dom_node.h"

namespace pr_impl {

namespace {

// A rectangle in the viewport's coordinates, in CSS pixels, by its edges.
struct Edges {
    double left;
    double top;
    double right;
    double bottom;
};

double px(PrLayoutUnit unit) {
    return prLayoutUnitToPxDouble(unit);
}

Edges edgesOf(PrDomRect rect) {
    return Edges{rect.x, rect.y, rect.x + rect.width, rect.y + rect.height};
}

Edges edgesOf(PrLayoutRect rect) {
    return Edges{px(rect.left), px(rect.top), px(rect.right), px(rect.bottom)};
}

PrDomRect rectOf(Edges edges) {
    return PrDomRect{edges.left, edges.top, edges.right - edges.left, edges.bottom - edges.top};
}

double areaOf(Edges edges) {
    return (edges.right - edges.left) * (edges.bottom - edges.top);
}

// Writes the intersection of `a` and `b` to `out`. Returns false if they do not meet. Rectangles that share only an
// edge meet, in a rectangle of no area.
bool intersect(Edges a, Edges b, Edges* out) {
    Edges meet{
        .left = prF64Max(a.left, b.left),
        .top = prF64Max(a.top, b.top),
        .right = prF64Min(a.right, b.right),
        .bottom = prF64Min(a.bottom, b.bottom),
    };
    if (meet.right < meet.left || meet.bottom < meet.top)
        return false;
    *out = meet;
    return true;
}

// Returns the rectangle grown outward by the margin's offsets, top, right, bottom and left. A percentage of the left or
// right offset is of the rectangle's width, and one of the top or bottom offset is of its height, so that a margin in
// percentages grows the rectangle in proportion along each axis. The specification resolves every percentage against
// the width (intersection-observer/#intersection-observer-interface).
Edges grow(Edges edges, const CssIntersectionOffset margin[4]) {
    double width = edges.right - edges.left;
    double height = edges.bottom - edges.top;
    auto resolve = [&](const CssIntersectionOffset& offset, double base) {
        return offset.percent ? offset.value * base / 100 : offset.value;
    };
    return Edges{
        edges.left - resolve(margin[3], width), edges.top - resolve(margin[0], height),
        edges.right + resolve(margin[1], width), edges.bottom + resolve(margin[2], height),
    };
}

// Reads a margin of one to four absolute lengths or percentages into its four offsets
// (intersection-observer/#parse-a-margin). Returns false if `text` is not one.
bool parseMargin(PrStringView text, CssIntersectionOffset out[4]) {
    CssTokenArray tokens = {};
    CssTokenScratch scratch = {};
    cssTokenize(&tokens, &scratch, text);
    CssIntersectionOffset offsets[4] = {};
    uint32_t count = 0;
    bool ok = true;
    for (uint32_t i = 0; ok && i < cssTokenCount(&tokens); ++i) {
        CssTokenKind kind = cssTokenKind(&tokens, i);
        if (kind == CssTokenKind_Whitespace)
            continue;
        PrCssUnit unit = kind == CssTokenKind_Dimension ? cssTokenUnit(&tokens, i) : PrCssUnit_Unknown;
        bool length = unit != PrCssUnit_Unknown && cssUnitCategory(unit) == CssUnitCategory_Length && cssUnitScale(unit) != 0;
        ok = count < 4 && (length || kind == CssTokenKind_Percentage);
        // A length is a whole number of pixels, toward zero.
        if (ok) {
            double number = cssTokenNumber(&tokens, i);
            double pixels = kind == CssTokenKind_Percentage ? 0 : cssUnitToCanonical(number, unit);
            if (kind == CssTokenKind_Percentage)
                offsets[count++] = CssIntersectionOffset{number, true};
            else
                offsets[count++] = CssIntersectionOffset{pixels < 0 ? -prF64Floor(-pixels) : prF64Floor(pixels), false};
        }
    }
    cssTokenArrayReset(&tokens);
    cssTokenScratchReset(&scratch);
    if (!ok)
        return false;
    if (count == 0)
        offsets[count++] = CssIntersectionOffset{0, false};
    // One offset is every side's, two are the vertical and the horizontal sides', and three leave the left the right's.
    out[0] = offsets[0];
    out[1] = count > 1 ? offsets[1] : offsets[0];
    out[2] = count > 2 ? offsets[2] : offsets[0];
    out[3] = count > 3 ? offsets[3] : out[1];
    return true;
}

// Returns the margin's offsets serialized, each a number followed by px or %, separated by spaces.
PrRawString serializeMargin(const CssIntersectionOffset margin[4]) {
    PrTextBuffer text = {};
    for (uint32_t i = 0; i < 4; ++i) {
        if (i != 0)
            prTextBufferAppendChar(&text, ' ');
        cssSerializeNumber(&text, margin[i].value);
        prTextBufferAppend(&text, margin[i].percent ? "%" : "px");
    }
    return prTextBufferTake(&text);
}

// Returns true if `node` is one of the shadow-including descendants of `ancestor`.
bool isDescendant(const PrDomNode* node, const PrDomNode* ancestor) {
    for (const PrDomNode* at = domShadowIncludingParent(node); at != nullptr; at = domShadowIncludingParent(at)) {
        if (at == ancestor)
            return true;
    }
    return false;
}

// Returns the box that the target's intersection is clipped from: its own box, or for an SVG element that CSS does not
// lay out, the box of the nearest element around it that CSS lays out. Returns kPrLayoutNodeNone if the target is not
// rendered.
PrLayoutNode clippedBoxOf(PrCssPresentation* presentation, const PrDomElement* target) {
    PrLayoutNode box = cssPresentationBox(presentation, target);
    if (box != kPrLayoutNodeNone || target->space != PrDomNamespace_Svg)
        return box;
    for (const PrDomNode* at = domFlatParent(target); at != nullptr; at = domFlatParent(at)) {
        const PrDomElement* element = domElementFromNode(at);
        if (element == nullptr)
            return kPrLayoutNodeNone;
        box = cssPresentationBox(presentation, element);
        if (box != kPrLayoutNodeNone)
            return box;
    }
    return kPrLayoutNodeNone;
}

// Returns the content clip `clip` of the box `node`, grown by the observer's scroll margin if the box is a scroll
// container (intersection-observer/#dom-intersectionobserver-scrollmargin).
Edges clipEdgesOf(const PrCssIntersectionObserver* observer, PrLayoutTree* tree, PrLayoutNode node, PrLayoutRect clip) {
    Edges edges = edgesOf(clip);
    PrLayoutScrollInfo info{};
    if (prLayoutNodeScrollInfo(tree, node, &info) && info.scrollContainer)
        edges = grow(edges, observer->scrollMargin);
    return edges;
}

// Returns the observer's root intersection rectangle, grown by its root margin
// (intersection-observer/#intersection-observer-interface). A root that is a document, or no root, gives the document's
// viewport. A root element with a content clip gives that clip, which the scroll margin also grows if the root is a
// scroll container. Any other root element gives its bounding box.
Edges rootBoundsOf(const PrCssIntersectionObserver* observer, PrCssPresentation* presentation) {
    const PrDomNode* root = observer->root;
    PrDomElement* element = root != nullptr ? domElementFromNode(const_cast<PrDomNode*>(root)) : nullptr;
    if (element == nullptr) {
        PrDomDocument* document = root != nullptr ? root->document : observer->document;
        PrLayoutVec extent = cssViewViewportPort(document);
        return grow(Edges{0, 0, px(extent.x), px(extent.y)}, observer->rootMargin);
    }
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    PrLayoutNode node = cssPresentationBox(presentation, element);
    PrLayoutRect clip{};
    if (node != kPrLayoutNodeNone && prLayoutNodeContentClip(tree, node, &clip))
        return grow(clipEdgesOf(observer, tree, node, clip), observer->rootMargin);
    return grow(edgesOf(prCssElementGetBoundingClientRect(element)), observer->rootMargin);
}

// What an update found of a target: its bounding box, and the part of it that shows within the root. A target that the
// update could not measure against the root (`measured` false) has empty rectangles.
struct Intersection {
    Edges target;
    Edges shown;
    bool intersecting;
    bool measured;
};

// Computes the intersection of the target with the observer's root
// (intersection-observer/#calculate-intersection-rect-algo): its bounding box, cut by the content clip of each ancestor
// box up to the root, where a scroll container's clip is first grown by the scroll margin, and then cut by the root's
// rectangle. A target that is not rendered, in another document, or not inside an element root is not measured, and
// intersects nothing.
Intersection intersectionOf(const PrCssIntersectionObserver* observer, PrCssPresentation* presentation,
        PrDomElement* target, Edges rootBounds) {
    Intersection result{};
    PrLayoutNode node = clippedBoxOf(presentation, target);
    const PrDomNode* root = observer->root;
    PrDomDocument* document = root != nullptr ? root->document : observer->document;
    PrDomElement* rootElement = root != nullptr ? domElementFromNode(const_cast<PrDomNode*>(root)) : nullptr;
    if (node == kPrLayoutNodeNone || target->document != document || (rootElement != nullptr && !isDescendant(target, root)))
        return result;
    result.measured = true;
    result.target = edgesOf(prCssElementGetBoundingClientRect(target));
    Edges shown = result.target;
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    PrLayoutNode rootNode = rootElement != nullptr ? cssPresentationBox(presentation, rootElement) : kPrLayoutNodeNone;
    for (PrLayoutNode container = prLayoutNodeClipContainer(tree, node); container != kPrLayoutNodeNone &&
            container != rootNode; container = prLayoutNodeClipContainer(tree, container)) {
        // A box outside an element root does not clip the target.
        const PrDomNode* owner = cssPresentationNodeFromLayout(presentation, container);
        if (rootElement != nullptr && (owner == nullptr || !isDescendant(owner, root)))
            break;
        PrLayoutRect rect{};
        if (!prLayoutNodeContentClip(tree, container, &rect))
            continue;
        if (!intersect(shown, clipEdgesOf(observer, tree, container, rect), &shown))
            return result;
    }
    result.intersecting = intersect(shown, rootBounds, &result.shown);
    return result;
}

// Returns the index of the first threshold above the ratio, or the number of thresholds if none is above it.
int32_t thresholdIndexOf(const RawArray<double>& thresholds, double ratio) {
    uint32_t index = 0;
    while (index < thresholds.count && thresholds.data[index] <= ratio)
        ++index;
    return int32_t(index);
}

// The position of the observation of `target`, or kHashMissing.
uint32_t findObservation(const PrCssIntersectionObserver* observer, const PrDomElement* target) {
    return observer->targets.find(uint64_t(uintptr_t(target)),
        [&](uint32_t at) { return uint64_t(uintptr_t(observer->observations.data[at].target)); });
}

// Ends the observation at `index`, whose place stays empty. The observations close up once most places are empty.
void removeObservation(PrCssIntersectionObserver* observer, uint32_t index) {
    CssIntersectionObservation& observation = observer->observations.data[index];
    observer->targets.index.erase(KeyIndex::hashOf(uint64_t(uintptr_t(observation.target))), index);
    domNodeRelease(observation.target);
    observation.target = nullptr;
    --observer->observing;
    RawArray<CssIntersectionObservation>& observations = observer->observations;
    if (observer->observing * 2 < observations.count) {
        uint32_t kept = 0;
        for (uint32_t i = 0; i < observations.count; ++i) {
            if (observations.data[i].target != nullptr)
                observations.data[kept++] = observations.data[i];
        }
        observations.count = kept;
        observer->targets.rebuild(kept, [&](uint32_t at) { return uint64_t(uintptr_t(observations.data[at].target)); });
    }
    if (observer->observing == 0 && observer->callback.observing != nullptr)
        observer->callback.observing(observer->callback.context, observer, false);
}

// Computes each observation of the observer at `time`, and queues an entry for each that crossed a threshold, or began
// or stopped intersecting. Returns true if it queued an entry.
bool update(PrCssIntersectionObserver* observer, PrCssPresentation* presentation, double time) {
    Edges rootBounds = rootBoundsOf(observer, presentation);
    bool queued = false;
    for (uint32_t i = 0; i < observer->observations.count; ++i) {
        CssIntersectionObservation& observation = observer->observations.data[i];
        if (observation.target == nullptr ||
                (observation.updated && time - observation.lastUpdateTime < double(observer->delay)))
            continue;
        observation.updated = true;
        observation.lastUpdateTime = time;
        Intersection found = intersectionOf(observer, presentation, observation.target, rootBounds);
        double targetArea = areaOf(found.target);
        double ratio = targetArea > 0 ? areaOf(found.shown) / targetArea : found.intersecting ? 1 : 0;
        int32_t thresholdIndex = thresholdIndexOf(observer->thresholds, ratio);
        // A target intersects only once it reaches a threshold (w3c/IntersectionObserver#432), so that a target below
        // the lowest threshold is reported as not intersecting.
        bool intersecting = found.intersecting && thresholdIndex > 0;
        // The engine cannot rule out that other content covers the target, so no target is visible
        // (intersection-observer/#calculate-visibility-algo).
        bool visible = false;
        if (thresholdIndex != observation.previousThresholdIndex ||
                intersecting != observation.previousIsIntersecting || visible != observation.previousIsVisible) {
            domNodeRetain(observation.target);
            // A target that was not measured against the root reports empty root bounds.
            observer->queued.push(PrCssIntersectionObserverEntry{
                .time = time,
                .rootBounds = found.measured ? rectOf(rootBounds) : PrDomRect{},
                .boundingClientRect = rectOf(found.target),
                .intersectionRect = rectOf(found.shown),
                .intersectionRatio = ratio,
                .target = observation.target,
                .isIntersecting = intersecting,
                .isVisible = visible,
            });
            queued = true;
        }
        observation.previousThresholdIndex = thresholdIndex;
        observation.previousIsIntersecting = intersecting;
        observation.previousIsVisible = visible;
    }
    return queued;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prCssIntersectionObserverCreate(PrDomDocument* document, const PrCssIntersectionObserverInit* init,
        const PrCssIntersectionCallback* callback, PrCssIntersectionObserver* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    CssIntersectionOffset rootMargin[4];
    CssIntersectionOffset scrollMargin[4];
    if (!parseMargin(init->rootMargin, rootMargin) || !parseMargin(init->scrollMargin, scrollMargin))
        return PrStatus_Syntax;
    for (uint32_t i = 0; i < init->thresholdCount; ++i) {
        double threshold = init->thresholds[i];
        if (!(threshold >= 0 && threshold <= 1))
            return PrStatus_OutOfRange;
    }
    PrCssIntersectionObserver* observer = allocZeroed<PrCssIntersectionObserver>();
    observer->references = 1;
    observer->document = document;
    domNodeRetain(document);
    observer->root = init->root;
    if (init->root != nullptr)
        domNodeRetain(init->root);
    observer->callback = *callback;
    if (callback->retain != nullptr)
        callback->retain(callback->context);
    for (uint32_t i = 0; i < 4; ++i) {
        observer->rootMargin[i] = rootMargin[i];
        observer->scrollMargin[i] = scrollMargin[i];
    }
    for (uint32_t i = 0; i < init->thresholdCount; ++i) {
        // Each threshold goes in its place among the ones before it, which keeps them ascending.
        uint32_t at = observer->thresholds.count;
        while (at > 0 && observer->thresholds.data[at - 1] > init->thresholds[i])
            --at;
        observer->thresholds.insert(at, init->thresholds[i]);
    }
    if (observer->thresholds.count == 0)
        observer->thresholds.push(0);
    // A visibility tracker updates at most every 100 ms (intersection-observer/#initialize-new-intersection-observer).
    observer->delay = init->trackVisibility && init->delay < 100 ? 100 : init->delay;
    observer->trackVisibility = init->trackVisibility;
    cssDocumentRoot(document)->intersectionObservers.push(observer);
    *out = observer;
    return PrStatus_Ok;
}

void prCssIntersectionObserverRetain(PrCssIntersectionObserver* observer) {
    ++observer->references;
}

void prCssIntersectionObserverRelease(PrCssIntersectionObserver* PR_NULLABLE observer) {
    if (observer == nullptr || --observer->references != 0)
        return;
    RawArray<PrCssIntersectionObserver* PR_NONNULL>& observers =
        cssDocumentRoot(observer->document)->intersectionObservers;
    for (uint32_t i = 0; i < observers.count; ++i) {
        if (observers.data[i] == observer) {
            observers.erase(i);
            break;
        }
    }
    for (uint32_t i = 0; i < observer->observations.count; ++i)
        domNodeRelease(observer->observations.data[i].target);
    observer->observations.reset();
    observer->targets.reset();
    for (uint32_t i = observer->queuedHead; i < observer->queued.count; ++i)
        domNodeRelease(observer->queued.data[i].target);
    observer->queued.reset();
    observer->thresholds.reset();
    if (observer->callback.release != nullptr)
        observer->callback.release(observer->callback.context);
    domNodeRelease(observer->root);
    domNodeRelease(observer->document);
    prMemoryFree(observer);
}

PrDomNode* PR_NULLABLE prCssIntersectionObserverRoot(const PrCssIntersectionObserver* observer) {
    return observer->root;
}

int32_t prCssIntersectionObserverDelay(const PrCssIntersectionObserver* observer) {
    return observer->delay;
}

bool prCssIntersectionObserverTrackVisibility(const PrCssIntersectionObserver* observer) {
    return observer->trackVisibility;
}

PrRawString prCssIntersectionObserverRootMargin(const PrCssIntersectionObserver* observer) {
    return serializeMargin(observer->rootMargin);
}

PrRawString prCssIntersectionObserverScrollMargin(const PrCssIntersectionObserver* observer) {
    return serializeMargin(observer->scrollMargin);
}

const double* prCssIntersectionObserverThresholds(const PrCssIntersectionObserver* observer, uint32_t* count) {
    *count = observer->thresholds.count;
    return observer->thresholds.data;
}

void prCssIntersectionObserverObserve(PrCssIntersectionObserver* observer, PrDomElement* target) {
    if (findObservation(observer, target) != kHashMissing)
        return;
    domNodeRetain(target);
    observer->targets.insert(uint64_t(uintptr_t(target)), observer->observations.count);
    observer->observations.push(CssIntersectionObservation{.target = target, .previousThresholdIndex = -1});
    if (++observer->observing == 1 && observer->callback.observing != nullptr)
        observer->callback.observing(observer->callback.context, observer, true);
}

void prCssIntersectionObserverUnobserve(PrCssIntersectionObserver* observer, PrDomElement* target) {
    uint32_t at = findObservation(observer, target);
    if (at != kHashMissing)
        removeObservation(observer, at);
}

void prCssIntersectionObserverDisconnect(PrCssIntersectionObserver* observer) {
    for (uint32_t i = observer->observations.count; i-- != 0 && observer->observing != 0;) {
        if (i < observer->observations.count && observer->observations.data[i].target != nullptr)
            removeObservation(observer, i);
    }
}

bool prCssIntersectionObserverIsObserving(const PrCssIntersectionObserver* observer) {
    return observer->observing != 0;
}

uint32_t prCssIntersectionObserverTakeRecords(PrCssIntersectionObserver* observer,
        PrCssIntersectionObserverEntry* out, uint32_t capacity) {
    uint32_t waiting = observer->queued.count - observer->queuedHead;
    uint32_t taken = capacity < waiting ? capacity : waiting;
    for (uint32_t i = 0; i < taken; ++i)
        out[i] = observer->queued.data[observer->queuedHead + i];
    observer->queuedHead += taken;
    if (observer->queuedHead == observer->queued.count) {
        observer->queued.count = 0;
        observer->queuedHead = 0;
    }
    return taken;
}

bool prCssDocumentIntersectionObservationsPending(const PrDomDocument* document) {
    const CssRoot* root = document->style;
    for (uint32_t i = 0; root != nullptr && i < root->intersectionObservers.count; ++i) {
        const PrCssIntersectionObserver* observer = root->intersectionObservers.data[i];
        for (uint32_t j = 0; j < observer->observations.count; ++j) {
            const CssIntersectionObservation& observation = observer->observations.data[j];
            if (observation.target != nullptr && !observation.updated)
                return true;
        }
    }
    return false;
}

bool prCssDocumentUpdateIntersectionObservations(PrDomDocument* document, double time) {
    CssRoot* root = cssDocumentRoot(document);
    bool observing = false;
    for (uint32_t i = 0; i < root->intersectionObservers.count && !observing; ++i)
        observing = root->intersectionObservers.data[i]->observing != 0;
    PrCssPresentation* presentation = cssPresentationOf(document);
    if (!observing || presentation == nullptr)
        return false;
    cssPresentationFlush(presentation);
    bool queued = false;
    for (uint32_t i = 0; i < root->intersectionObservers.count; ++i)
        queued = update(root->intersectionObservers.data[i], presentation, time) || queued;
    if (!queued || root->intersectionTaskQueued)
        return false;
    root->intersectionTaskQueued = true;
    return true;
}

void prCssDocumentNotifyIntersectionObservers(PrDomDocument* document) {
    CssRoot* root = cssDocumentRoot(document);
    root->intersectionTaskQueued = false;
    // The callbacks may create observers and free them, so the notification holds the observers that it calls.
    RawArray<PrCssIntersectionObserver* PR_NONNULL> observers;
    for (uint32_t i = 0; i < root->intersectionObservers.count; ++i) {
        prCssIntersectionObserverRetain(root->intersectionObservers.data[i]);
        observers.push(root->intersectionObservers.data[i]);
    }
    for (uint32_t i = 0; i < observers.count; ++i) {
        PrCssIntersectionObserver* observer = observers.data[i];
        if (observer->queued.count != observer->queuedHead)
            observer->callback.invoke(observer->callback.context, observer);
    }
    for (uint32_t i = 0; i < observers.count; ++i)
        prCssIntersectionObserverRelease(observers.data[i]);
    observers.reset();
}
