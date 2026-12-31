#include "dom/src/dom_event.h"

#include "pr/alloc.h"
#include "pr/string_ops.h"
#include "pr/time.h"

#include "dom/src/dom_abort.h"
#include "dom/src/dom_control.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_event_handler.h"
#include "dom/src/dom_hooks.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_slot.h"
#include "dom/src/dom_use.h"

namespace pr_impl {
namespace {

void retain(const PrDomEventListener& callback) {
    if (callback.retain != nullptr)
        callback.retain(callback.context);
}

void release(const PrDomEventListener& callback) {
    if (callback.release != nullptr)
        callback.release(callback.context);
}

void remove(DomListeners* listeners, uint32_t index) {
    DomListener entry = listeners->entries.data[index];
    listeners->entries.erase(index);
    prRawStringReset(&entry.type);
    release(entry.callback);
    if (entry.signal != nullptr) {
        prDomAbortSignalRemove(entry.signal, entry.abortId);
        domAbortSignalRelease(entry.signal);
    }
}

// Returns true if a listener for `type` can cancel a wheel: it listens for wheel events, and `passive` is not set.
bool blocksWheel(PrStringView type, bool passive) {
    return !passive && type == "wheel";
}

// Tells the presentation of the target's document that the target gained or lost a listener that can cancel a wheel,
// which changes where a user's wheel waits for the document.
void wheelListenersChanged(PrDomEventTarget* target) {
    if (PrDomElement* element = domElementFromNode(domNodeFromTarget(target)))
        domNotifyWheelListenersChanged(element);
}

DomEventHandlerEntry* PR_NULLABLE findHandler(const DomListeners* PR_NULLABLE listeners, PrDomEventHandler handler) {
    if (listeners == nullptr)
        return nullptr;
    for (uint32_t i = 0; i < listeners->handlers.count; ++i) {
        if (listeners->handlers.data[i].handler == handler)
            return &listeners->handlers.data[i];
    }
    return nullptr;
}

// html/#the-event-handler-processing-algorithm, run as the listener for the handlers of the target `context`. The
// handler is the one for the event's type. A Window's onerror receives an ErrorEvent of type error as its members, and
// is canceled by true. onbeforeunload's value is a string or null, and a string cancels a BeforeUnloadEvent of type
// beforeunload and becomes its returnValue if it has none. Any other handler cancels its event by false.
void processHandler(void* PR_NULLABLE context, PrDomEvent* handle) {
    PrDomEventTarget* target = static_cast<PrDomEventTarget*>(context);
    PrDomEvent* event = reinterpret_cast<PrDomEvent*>(handle);
    DomListeners* listeners = target->listeners;
    PrDomEventHandlerCallback callback = {};
    PrDomEventHandler which = 0;
    for (uint32_t i = 0; listeners != nullptr && i < listeners->handlers.count; ++i) {
        const DomEventHandlerEntry& handler = listeners->handlers.data[i];
        if (handler.listening && domEventHandlerTypeFor(target, handler.handler) == prRawStringView(&event->type)) {
            callback = domEventHandler(target, handler.handler);
            which = handler.handler;
            break;
        }
    }
    if (callback.invoke == nullptr)
        return;
    PrDomEventHandlerCall call = PrDomEventHandlerCall_Event;
    if (event->kind == PrDomEventKind_Error && prRawStringView(&event->type) == "error" &&
            event->currentTarget != nullptr && event->currentTarget->type == DomTargetType_Window)
        call = PrDomEventHandlerCall_Error;
    else if (which == PrDomEventHandler_onbeforeunload)
        call = PrDomEventHandlerCall_BeforeUnload;
    if (callback.retain != nullptr)
        callback.retain(callback.context);
    PrRawString returned = prRawStringNull();
    PrDomEventHandlerResult result = callback.invoke(callback.context, handle, call, &returned);
    if (callback.release != nullptr)
        callback.release(callback.context);
    switch (call) {
        case PrDomEventHandlerCall_Error:
            if (result == PrDomEventHandlerResult_True)
                domEventCancel(event);
            break;
        case PrDomEventHandlerCall_BeforeUnload:
            if (result == PrDomEventHandlerResult_String && event->kind == PrDomEventKind_BeforeUnload &&
                    prRawStringView(&event->type) == "beforeunload") {
                domEventCancel(event);
                if (prRawStringView(&event->history->returnValue).size == 0)
                    prRawStringReplace(&event->history->returnValue, prRawStringView(&returned));
            }
            break;
        default:
            if (result == PrDomEventHandlerResult_False)
                domEventCancel(event);
            break;
    }
    prRawStringReset(&returned);
}

// Returns the listener for an event handler of `target`. Each of the target's handlers is for a different type, and the
// type distinguishes their listeners.
PrDomEventListener handlerListener(PrDomEventTarget* target) {
    return PrDomEventListener{processHandler, target, 0, nullptr, nullptr};
}

void releaseHandler(DomEventHandlerEntry* handler) {
    if (handler->value.release != nullptr)
        handler->value.release(handler->value.context);
    handler->value = {};
    prRawStringReset(&handler->raw);
    handler->element = nullptr;
}

// Returns the entry of the event handler `handler` of `target`, creating it if the target has none.
DomEventHandlerEntry* entryOf(PrDomEventTarget* target, PrDomEventHandler handler) {
    DomEventHandlerEntry* entry = findHandler(target->listeners, handler);
    if (entry != nullptr)
        return entry;
    if (target->listeners == nullptr)
        target->listeners = allocZeroed<DomListeners>();
    DomEventHandlerEntry& added = target->listeners->handlers.emplace();
    added = DomEventHandlerEntry{{}, {}, nullptr, handler, false};
    return &added;
}

// html/#activate-an-event-handler
void activate(PrDomEventTarget* target, DomEventHandlerEntry* entry) {
    if (entry->listening)
        return;
    PrDomEventListener listener = handlerListener(target);
    domListenerAdd(target, domEventHandlerTypeFor(target, entry->handler), &listener, nullptr);
    entry->listening = true;
}

bool matches(const DomListener& entry, PrStringView type, const PrDomEventListener* callback, bool capture) {
    return entry.capture == capture && entry.callback.invoke == callback->invoke &&
        entry.callback.identity == callback->identity && prRawStringView(&entry.type) == type;
}

// dom/#get-the-parent: returns a node's parent, a shadow root's host, or a document's Window, for an event of `type`
// that is composed if `composed` is set. A shadow root has no parent if the event is not composed and the shadow root
// is the root of the event's target. A document has no parent for a load event. `origin` is the target that the path
// starts from.
PrDomEventTarget* PR_NULLABLE parentOf(PrDomEventTarget* target, PrStringView type, bool composed, PrDomEventTarget* origin) {
    PrDomNode* node = domNodeFromTarget(target);
    if (node == nullptr)
        return nullptr;
    if (node->type == PrDomNodeType_Document)
        return type == "load" ? nullptr : static_cast<PrDomDocument*>(node)->global;
    if (PrDomShadowRoot* shadow = domNodeShadowRoot(node)) {
        PrDomNode* start = domNodeFromTarget(origin);
        bool own = start != nullptr && domNodeRoot(start) == shadow;
        return !composed && own ? nullptr : shadow->host;
    }
    // The parent of a slottable in the path is the slot that it is assigned to.
    if (node->document->slots != nullptr) {
        if (PrDomElement* slot = domAssignedSlot(node))
            return slot;
    }
    return domNodeParent(node);
}

// Returns true if `event` is one of the user's presses or clicks, which no disabled form control hears
// (html/#enabling-and-disabling-form-controls:-the-disabled-attribute). The press stops with the click that it leads
// to.
bool stopsAtDisabled(const PrDomEvent* event) {
    PrStringView type = prRawStringView(&event->type);
    return event->trusted && (event->kind == PrDomEventKind_Mouse || event->kind == PrDomEventKind_Pointer) &&
        (type == "mousedown" || type == "mouseup" || type == "click");
}

// Returns true if `target` is a disabled button, input, select or textarea.
bool isDisabledControl(PrDomEventTarget* target) {
    PrDomNode* node = domNodeFromTarget(target);
    PrDomElement* element = node != nullptr ? domElementFromNode(node) : nullptr;
    if (element == nullptr || element->space != PrDomNamespace_Html)
        return false;
    switch (element->tag) {
        case PrDomTag_Button:
        case PrDomTag_Input:
        case PrDomTag_Select:
        case PrDomTag_Textarea:
            return domElementDisabled(element);
        default:
            return false;
    }
}

// Returns true if `ancestor` is a shadow-including inclusive ancestor of `node`
// (dom/#concept-shadow-including-inclusive-ancestor).
bool shadowIncludingAncestor(const PrDomNode* ancestor, const PrDomNode* PR_NULLABLE node) {
    for (; node != nullptr; node = domShadowIncludingParent(node)) {
        if (node == ancestor)
            return true;
    }
    return false;
}

// dom/#retarget: returns `target` if it is in a tree that `other` is in or is under. Otherwise replaces `target` with
// the host of the shadow root that it is in, and repeats.
PrDomEventTarget* PR_NULLABLE retarget(PrDomEventTarget* PR_NULLABLE target, PrDomEventTarget* PR_NULLABLE other) {
    PrDomNode* within = other != nullptr ? domNodeFromTarget(other) : nullptr;
    for (;;) {
        PrDomNode* node = domNodeFromTarget(target);
        PrDomShadowRoot* shadow = node != nullptr ? domNodeShadowRoot(domNodeRoot(node)) : nullptr;
        if (shadow == nullptr || (within != nullptr && shadowIncludingAncestor(shadow, within)))
            return target;
        target = shadow->host;
    }
}

// Retargets each touch of `list` against `target`, from its unadjusted target (touch-events/#retargeting).
void retargetTouches(PrDomTouchList* list, PrDomEventTarget* PR_NULLABLE target) {
    for (PrDomTouch* touch : list->items)
        domEventTargetAssign(&touch->target, retarget(touch->init.target, target));
}

// Sets the target of an event that is dispatching. The touches of a TouchEvent are retargeted against it, and the
// coalesced and predicted events of a trusted PointerEvent take it too
// (pointerevents4/#dom-pointerevent-getcoalescedevents).
void assignTarget(PrDomEvent* event, PrDomEventTarget* PR_NULLABLE target) {
    domEventTargetAssign(&event->target, target);
    if (const DomTouchEventData* touch = event->touch) {
        retargetTouches(touch->touches, target);
        retargetTouches(touch->targetTouches, target);
        retargetTouches(touch->changedTouches, target);
    }
    if (event->pointer == nullptr || !event->trusted)
        return;
    for (PrDomPointerEvent* item : event->pointer->coalesced)
        domEventTargetAssign(&item->target, target);
    for (PrDomPointerEvent* item : event->pointer->predicted)
        domEventTargetAssign(&item->target, target);
}

// dom/#concept-event-listener-invoke for the capture listeners, or for the other listeners. The listeners are those
// that the target has when invocation starts, in the order in which they were added. A listener that is removed during
// invocation is not called.
void invokeListeners(PrDomEventTarget* owner, PrDomEvent* event, bool capture, bool handlers);

void invoke(PrDomEventTarget* target, PrDomEvent* event, bool capture) {
    if (event->stopPropagation)
        return;
    event->currentTarget = target;
    if (target->listeners != nullptr)
        invokeListeners(target, event, capture, true);
    // An instance in a use element's shadow tree also listens with its original's listeners
    // (SVG2/struct.html#UseEventHandling). Its event handlers are its own, from the attributes that it copies.
    PrDomElement* element = domElementFromNode(domNodeFromTarget(target));
    if (element == nullptr || element->space != PrDomNamespace_Svg || event->stopImmediatePropagation)
        return;
    PrDomNode* original = domNodeShadowRoot(domNodeRoot(element)) != nullptr ? domNodeUseOriginal(element) : nullptr;
    if (original != nullptr && original->listeners != nullptr)
        invokeListeners(original, event, capture, false);
}

// Calls the listeners of `owner`, which has some, for the event's phase, in order, with the event's current target. The
// listeners of event handlers are called only if `handlers` is set.
void invokeListeners(PrDomEventTarget* owner, PrDomEvent* event, bool capture, bool handlers) {
    DomListeners* listeners = owner->listeners;
    uint64_t last = listeners->nextId;
    uint64_t previous = 0;
    // Finds the next registration after each call, because a call may add or remove registrations.
    for (;;) {
        uint32_t index = 0;
        for (; index < listeners->entries.count; ++index) {
            const DomListener& entry = listeners->entries.data[index];
            if (entry.id > previous && entry.id <= last && entry.capture == capture &&
                    prRawStringView(&entry.type) == prRawStringView(&event->type) &&
                    (handlers || entry.callback.invoke != processHandler))
                break;
        }
        if (index == listeners->entries.count)
            return;
        DomListener entry = listeners->entries.data[index];
        previous = entry.id;
        retain(entry.callback);
        if (entry.once) {
            remove(listeners, index);
            if (blocksWheel(prRawStringView(&event->type), entry.passive))
                wheelListenersChanged(owner);
        }
        event->inPassiveListener = entry.passive;
        entry.callback.invoke(entry.callback.context, reinterpret_cast<PrDomEvent*>(event));
        event->inPassiveListener = false;
        release(entry.callback);
        if (event->stopImmediatePropagation)
            return;
    }
}

// The listener that an abort algorithm removes. The listener's removal removes the algorithm, so the target outlives
// it.
struct ListenerAbort {
    PrDomEventTarget* target;
    uint64_t id;
};

// Removes a listener whose signal aborted (dom/#add-an-event-listener).
void removeOnAbort(void* PR_NULLABLE context, PrDomAbortSignal*) {
    ListenerAbort* abort = static_cast<ListenerAbort*>(context);
    DomListeners* listeners = abort->target->listeners;
    for (uint32_t i = 0; i < listeners->entries.count; ++i) {
        if (listeners->entries.data[i].id == abort->id) {
            const DomListener& entry = listeners->entries.data[i];
            bool wheel = blocksWheel(prRawStringView(&entry.type), entry.passive);
            remove(listeners, i);
            if (wheel)
                wheelListenersChanged(abort->target);
            return;
        }
    }
}

// Removes every listener and handler, and keeps the storage of the lists.
void clearListeners(DomListeners* listeners) {
    while (listeners->entries.count != 0)
        remove(listeners, listeners->entries.count - 1);
    for (uint32_t i = 0; i < listeners->handlers.count; ++i)
        releaseHandler(&listeners->handlers.data[i]);
    listeners->handlers.clear();
}

// Returns true if `item` is an element with activation behavior, according to the host of its document.
bool hasActivationBehavior(PrDomEventTarget* item) {
    PrDomElement* element = domElementFromNode(domNodeFromTarget(item));
    if (element == nullptr)
        return false;
    const DomDocumentHost* host = element->document->host;
    return host != nullptr && host->activates != nullptr && host->activates(host->context, element);
}

} // namespace

void domEventTargetRetain(PrDomEventTarget* target) {
    if (PrDomNode* node = domNodeFromTarget(target)) {
        domNodeRetain(node);
        return;
    }
    if ((target->type & DomTargetTypeFlag_Counted) != 0) {
        ++static_cast<DomCountedTarget*>(target)->references;
        return;
    }
    if ((target->type & DomTargetTypeFlag_Part) != 0) {
        domEventTargetRetain(static_cast<DomPartTarget*>(target)->owner);
        return;
    }
    switch (target->type) {
        case DomTargetType_EventTarget: ++static_cast<DomStandaloneTarget*>(target)->references; break;
        case DomTargetType_FontFaceSet: domNodeRetain(static_cast<DomDocumentTarget*>(target)->document); break;
        case DomTargetType_AbortSignal: domAbortSignalRetain(static_cast<PrDomAbortSignal*>(target)); break;
        default: break;
    }
}

void domEventTargetRelease(PrDomEventTarget* PR_NULLABLE target) {
    if (target == nullptr)
        return;
    if (PrDomNode* node = domNodeFromTarget(target)) {
        domNodeRelease(node);
        return;
    }
    if ((target->type & DomTargetTypeFlag_Counted) != 0) {
        DomCountedTarget* counted = static_cast<DomCountedTarget*>(target);
        if (--counted->references == 0)
            counted->destroy(counted);
        return;
    }
    if ((target->type & DomTargetTypeFlag_Part) != 0) {
        domEventTargetRelease(static_cast<DomPartTarget*>(target)->owner);
        return;
    }
    switch (target->type) {
        case DomTargetType_EventTarget: {
            DomStandaloneTarget* standalone = static_cast<DomStandaloneTarget*>(target);
            if (--standalone->references == 0) {
                domListenersDestroy(standalone->listeners);
                prMemoryFree(standalone);
            }
            break;
        }
        case DomTargetType_FontFaceSet: domNodeRelease(static_cast<DomDocumentTarget*>(target)->document); break;
        case DomTargetType_AbortSignal: domAbortSignalRelease(static_cast<PrDomAbortSignal*>(target)); break;
        default: break;
    }
}

void domEventTargetHold(PrDomEventTarget* target) {
    if (PrDomNode* node = domNodeFromTarget(target)) {
        domNodeHold(node);
        return;
    }
    if ((target->type & DomTargetTypeFlag_Part) != 0) {
        domEventTargetHold(static_cast<DomPartTarget*>(target)->owner);
        return;
    }
    domEventTargetRetain(target);
    ++target->holds;
}

void domEventTargetUnhold(PrDomEventTarget* PR_NULLABLE target) {
    if (target == nullptr)
        return;
    if (PrDomNode* node = domNodeFromTarget(target)) {
        domNodeUnhold(node);
        return;
    }
    if ((target->type & DomTargetTypeFlag_Part) != 0) {
        domEventTargetUnhold(static_cast<DomPartTarget*>(target)->owner);
        return;
    }
    PR_ASSERT(target->holds != 0);
    --target->holds;
    domEventTargetRelease(target);
}

void domEventTargetAssign(PrDomEventTarget* PR_NULLABLE* PR_NONNULL slot, PrDomEventTarget* PR_NULLABLE target) {
    if (*slot == target)
        return;
    if (target != nullptr)
        domEventTargetRetain(target);
    PrDomEventTarget* old = *slot;
    *slot = target;
    domEventTargetRelease(old);
}

void domEventStart(PrDomEvent* event, PrDomEventKind kind) {
    event->references = 1;
    event->type = prRawStringEmpty();
    event->kind = kind;
}

void domEventConstruct(PrDomEvent* event, PrStringView type, const PrDomEventInit& init) {
    PR_ASSERT(!prClockTimeIsNone(init.timeStamp));
    domEventInitialize(event, type, init.bubbles, init.cancelable);
    event->composed = init.composed;
    event->timeStamp = init.timeStamp;
}

void domEventSetAnimation(PrDomEvent* event, PrStringView name, double elapsedTime, PrStringView pseudoElement) {
    event->animation = alloc<DomAnimationEventData>();
    *event->animation = DomAnimationEventData{prRawStringCopy(name), elapsedTime, prRawStringCopy(pseudoElement)};
}

void domEventSetError(PrDomEvent* event, PrStringView message, PrStringView filename, uint32_t lineno, uint32_t colno) {
    event->error = alloc<DomErrorEventData>();
    *event->error = DomErrorEventData{prRawStringCopy(message), prRawStringCopy(filename), lineno, colno};
}

void domEventRetain(PrDomEvent* event) {
    ++event->references;
}

void domEventRelease(PrDomEvent* PR_NULLABLE event) {
    if (event == nullptr || --event->references != 0)
        return;
    if (event->error != nullptr) {
        prRawStringReset(&event->error->message);
        prRawStringReset(&event->error->filename);
        prMemoryFree(event->error);
    }
    if (event->message != nullptr) {
        prRawStringReset(&event->message->data);
        prRawStringReset(&event->message->origin);
        prRawStringReset(&event->message->lastEventId);
        for (uint32_t i = 0; i < event->message->ports.count; ++i)
            domEventTargetRelease(event->message->ports.data[i]);
        event->message->ports.reset();
        prMemoryFree(event->message);
    }
    if (event->history != nullptr) {
        prRawStringReset(&event->history->oldUrl);
        prRawStringReset(&event->history->newUrl);
        prRawStringReset(&event->history->returnValue);
        prMemoryFree(event->history);
    }
    if (DomControlEventData* control = event->control) {
        domEventTargetRelease(control->source);
        domEntryListRelease(control->entries);
        prRawStringReset(&control->oldState);
        prRawStringReset(&control->newState);
        prRawStringReset(&control->command);
        prMemoryFree(control);
    }
    if (event->animation != nullptr) {
        prRawStringReset(&event->animation->name);
        prRawStringReset(&event->animation->pseudoElement);
        prMemoryFree(event->animation);
    }
    prMemoryFree(event->mouse);
    prMemoryFree(event->wheel);
    if (DomPointerEventData* pointer = event->pointer) {
        prRawStringReset(&pointer->pointerType);
        for (uint32_t i = 0; i < pointer->coalesced.count; ++i)
            prDomEventRelease(pointer->coalesced.data[i]);
        for (uint32_t i = 0; i < pointer->predicted.count; ++i)
            prDomEventRelease(pointer->predicted.data[i]);
        pointer->coalesced.reset();
        pointer->predicted.reset();
        prMemoryFree(pointer);
    }
    if (DomTouchEventData* touch = event->touch) {
        prDomTouchListRelease(touch->touches);
        prDomTouchListRelease(touch->targetTouches);
        prDomTouchListRelease(touch->changedTouches);
        prMemoryFree(touch);
    }
    if (event->keyboard != nullptr) {
        prRawStringReset(&event->keyboard->key);
        prRawStringReset(&event->keyboard->code);
        prMemoryFree(event->keyboard);
    }
    prRawStringReset(&event->composition);
    prDomDataTransferRelease(event->transfer);
    prRawStringReset(&event->inputType);
    event->path.reset();
    if (event->extra != nullptr)
        event->extra->destroy(event->extra);
    domEventTargetRelease(event->target);
    domEventTargetRelease(event->related);
    domEventTargetRelease(event->relatedTarget);
    prRawStringReset(&event->type);
    prMemoryFree(event);
}

void domEventInitialize(PrDomEvent* event, PrStringView type, bool bubbles, bool cancelable) {
    if (event->dispatching)
        return;
    event->initialized = true;
    event->stopPropagation = false;
    event->stopImmediatePropagation = false;
    event->canceled = false;
    event->trusted = false;
    domEventTargetAssign(&event->target, nullptr);
    prRawStringReset(&event->type);
    event->type = prRawStringCopy(type);
    event->bubbles = bubbles;
    event->cancelable = cancelable;
}

void domEventCancel(PrDomEvent* event) {
    if (event->cancelable && !event->inPassiveListener)
        event->canceled = true;
}

bool domEventDispatch(PrDomEventTarget* target, PrDomEvent* event, PrDomEventTarget* PR_NULLABLE targetOverride) {
    event->dispatching = true;
    PrDomEventTarget* origin = targetOverride != nullptr ? targetOverride : target;
    // A click that is a MouseEvent activates its target or, if the event bubbles, the nearest parent with activation
    // behavior.
    bool activation = (event->kind == PrDomEventKind_Mouse || event->kind == PrDomEventKind_Pointer) &&
        prRawStringView(&event->type) == "click";
    PrDomEventTarget* activationTarget = nullptr;
    // An event whose related target, retargeted against the target, is the target itself is dispatched to no one.
    // Otherwise its path ends at a parent that is its related target, unless the target is already under that parent.
    // The path of a user's press or click ends before a disabled control, which neither hears it nor passes it on.
    PrDomEventTarget* related = event->related;
    if (related == nullptr || retarget(related, target) != target || target == related) {
        PrDomEventTarget* scope = target;
        bool stops = stopsAtDisabled(event);
        for (PrDomEventTarget* item = target; item != nullptr;
                item = parentOf(item, prRawStringView(&event->type), event->composed, target)) {
            if (stops && isDisabledControl(item))
                break;
            PrDomNode* node = domNodeFromTarget(item);
            PrDomNode* scopeNode = domNodeFromTarget(scope);
            bool under = node == nullptr || (scopeNode != nullptr && shadowIncludingAncestor(domNodeRoot(scopeNode), node));
            if (item != target && !under) {
                if (related != nullptr && item == retarget(related, item))
                    break;
                scope = item;
            }
            if (activation && (item == target || event->bubbles) && activationTarget == nullptr &&
                    hasActivationBehavior(item))
                activationTarget = item;
            event->path.push(item);
        }
    }

    // The element that the click activates runs its legacy-pre-activation behavior before any listener sees the click.
    PrDomElement* activated = activationTarget != nullptr ? domElementFromNode(domNodeFromTarget(activationTarget)) : nullptr;
    const DomDocumentHost* activatedHost = activated != nullptr ? activated->document->host : nullptr;
    DomActivationSaved saved{};
    if (activated != nullptr) {
        domNodeRetain(activated);
        if (activatedHost != nullptr && activatedHost->preActivate != nullptr)
            activatedHost->preActivate(activatedHost->context, activated, &saved);
    }

    // The capture listeners run from the outermost target inward, and then the other listeners run from the target
    // outward. The non-capture listeners of the target's parents run only for an event that bubbles. Each listener sees
    // the target retargeted to its own tree. The first entry of the path is at the target. So is a host if the target
    // in its shadow tree is retargeted to it.
    for (uint32_t i = event->path.count; i-- > 0;) {
        assignTarget(event, retarget(origin, event->path.data[i]));
        domEventTargetAssign(&event->relatedTarget, retarget(related, event->path.data[i]));
        bool atTarget = i == 0 || event->target == event->path.data[i];
        event->phase = atTarget ? PrDomEventPhase_AtTarget : PrDomEventPhase_Capturing;
        invoke(event->path.data[i], event, true);
    }
    for (uint32_t i = 0; i < event->path.count; ++i) {
        assignTarget(event, retarget(origin, event->path.data[i]));
        domEventTargetAssign(&event->relatedTarget, retarget(related, event->path.data[i]));
        bool atTarget = i == 0 || event->target == event->path.data[i];
        if (!atTarget && !event->bubbles)
            continue;
        event->phase = atTarget ? PrDomEventPhase_AtTarget : PrDomEventPhase_Bubbling;
        invoke(event->path.data[i], event, false);
    }
    // dom/#concept-event-dispatch leaves the targets retargeted to the outermost tree, and clears them if that tree is
    // still a shadow tree.
    PrDomEventTarget* outermost = event->path.count != 0 ? event->path.last() : origin;
    assignTarget(event, retarget(origin, outermost));
    domEventTargetAssign(&event->relatedTarget, retarget(related, outermost));
    auto inShadow = [](PrDomEventTarget* PR_NULLABLE item) {
        PrDomNode* node = domNodeFromTarget(item);
        return node != nullptr && domNodeShadowRoot(domNodeRoot(node)) != nullptr;
    };
    // The touches' targets are the event's touch target list (dom/#event-touch-target-list).
    auto touchesInShadow = [&](const PrDomTouchList* list) {
        for (const PrDomTouch* touch : list->items) {
            if (inShadow(touch->target))
                return true;
        }
        return false;
    };
    const DomTouchEventData* touch = event->touch;
    if (inShadow(event->target) || inShadow(event->relatedTarget) ||
            (touch != nullptr && (touchesInShadow(touch->touches) || touchesInShadow(touch->targetTouches) ||
                touchesInShadow(touch->changedTouches)))) {
        assignTarget(event, nullptr);
        domEventTargetAssign(&event->relatedTarget, nullptr);
    }

    event->phase = PrDomEventPhase_None;
    event->currentTarget = nullptr;
    event->path.clear();
    event->dispatching = false;
    event->stopPropagation = false;
    event->stopImmediatePropagation = false;
    if (activated != nullptr) {
        if (!event->canceled && activatedHost != nullptr && activatedHost->activate != nullptr)
            activatedHost->activate(activatedHost->context, activated, event);
        else if (event->canceled && activatedHost != nullptr && activatedHost->cancelActivation != nullptr)
            activatedHost->cancelActivation(activatedHost->context, activated, &saved);
        if (saved.previous != nullptr)
            domNodeRelease(saved.previous);
        domNodeRelease(activated);
    }
    return !event->canceled;
}

PrDomEventTarget* PR_NULLABLE domRetarget(PrDomEventTarget* PR_NULLABLE target, PrDomEventTarget* PR_NULLABLE other) {
    return retarget(target, other);
}

bool domEventFire(PrDomEventTarget* target, PrStringView type, PrClockTime time, PrDomEventInit init,
        PrDomEventTarget* PR_NULLABLE targetOverride) {
    init.timeStamp = time;
    PrDomEvent* event = domEventCreate(type, init);
    event->trusted = true;
    bool proceed = domEventDispatch(target, event, targetOverride);
    domEventRelease(event);
    return proceed;
}

void domListenersDestroy(DomListeners* PR_NULLABLE listeners) {
    if (listeners == nullptr)
        return;
    clearListeners(listeners);
    listeners->entries.reset();
    listeners->handlers.reset();
    prMemoryFree(listeners);
}

void domListenersErase(PrDomEventTarget* target) {
    if (target->listeners == nullptr)
        return;
    bool wheel = domHasBlockingWheelListener(target);
    clearListeners(target->listeners);
    if (wheel)
        wheelListenersChanged(target);
}

// dom/#default-passive-value
bool domDefaultPassive(const PrDomEventTarget* target, PrStringView type) {
    if (type != "touchstart" && type != "touchmove" && type != "wheel" && type != "mousewheel")
        return false;
    if (target->type == DomTargetType_Window)
        return true;
    const PrDomNode* node = domNodeFromTarget(const_cast<PrDomEventTarget*>(target));
    if (node == nullptr)
        return false;
    PrDomDocument* document = node->document;
    return node == document || node == domDocumentElement(document) || node == domDocumentBody(document);
}

bool domHasBlockingWheelListener(const PrDomEventTarget* target) {
    const DomListeners* listeners = target->listeners;
    for (uint32_t i = 0; listeners != nullptr && i < listeners->entries.count; ++i) {
        const DomListener& entry = listeners->entries.data[i];
        if (blocksWheel(prRawStringView(&entry.type), entry.passive))
            return true;
    }
    return false;
}

bool domWheelPathBlocks(PrDomEventTarget* target) {
    for (PrDomEventTarget* item = target; item != nullptr; item = parentOf(item, "wheel", true, target)) {
        if (domHasBlockingWheelListener(item))
            return true;
    }
    return false;
}

void domListenerAdd(PrDomEventTarget* target, PrStringView type, const PrDomEventListener* callback,
        const PrDomAddEventListenerOptions* PR_NULLABLE options) {
    PrDomAddEventListenerOptions settings = {.passive = domDefaultPassive(target, type)};
    if (options != nullptr)
        settings = *options;
    if (settings.signal != nullptr && prDomAbortSignalAborted(settings.signal))
        return;
    if (target->listeners == nullptr)
        target->listeners = allocZeroed<DomListeners>();
    DomListeners* listeners = target->listeners;
    for (uint32_t i = 0; i < listeners->entries.count; ++i) {
        if (matches(listeners->entries.data[i], type, callback, settings.capture))
            return;
    }
    DomListener entry{
        .type = prRawStringCopy(type),
        .callback = *callback,
        .id = ++listeners->nextId,
        .capture = settings.capture,
        .passive = settings.passive,
        .once = settings.once,
    };
    retain(entry.callback);
    if (settings.signal != nullptr) {
        ListenerAbort* abort = alloc<ListenerAbort>();
        *abort = ListenerAbort{target, entry.id};
        PrDomAbortAlgorithm algorithm = {
            removeOnAbort,
            abort,
            nullptr,
            [](void* context) { prMemoryFree(context); },
        };
        entry.signal = settings.signal;
        entry.abortId = prDomAbortSignalAdd(settings.signal, &algorithm);
        domAbortSignalRetain(settings.signal);
    }
    listeners->entries.push(entry);
    if (blocksWheel(type, settings.passive))
        wheelListenersChanged(target);
}

void domListenerRemove(PrDomEventTarget* target, PrStringView type, const PrDomEventListener* callback, bool capture) {
    DomListeners* listeners = target->listeners;
    if (listeners == nullptr)
        return;
    for (uint32_t i = 0; i < listeners->entries.count; ++i) {
        if (matches(listeners->entries.data[i], type, callback, capture)) {
            bool wheel = blocksWheel(type, listeners->entries.data[i].passive);
            remove(listeners, i);
            if (wheel)
                wheelListenersChanged(target);
            return;
        }
    }
}

PrDomEventHandlerCallback domEventHandler(PrDomEventTarget* target, PrDomEventHandler handler) {
    DomEventHandlerEntry* entry = findHandler(target->listeners, handler);
    if (entry == nullptr)
        return PrDomEventHandlerCallback{};
    if (!prRawStringIsNull(&entry->raw)) {
        // A handler that does not compile becomes null, and stays null.
        PrRawString raw = entry->raw;
        entry->raw = {};
        PrDomElement* element = entry->element;
        entry->element = nullptr;
        const DomDocumentHost* host = element->document->host;
        PrDomEventHandlerCallback compiled = {};
        if (host != nullptr && host->compile(host->context, target, element, handler, prRawStringView(&raw), &compiled))
            entry->value = compiled;
        prRawStringReset(&raw);
    }
    return entry->value;
}

void domSetEventHandler(PrDomEventTarget* target, PrDomEventHandler handler,
        const PrDomEventHandlerCallback* PR_NULLABLE callback) {
    if ((target->type & DomTargetTypeFlag_Counted) != 0) {
        DomCountedTarget* counted = static_cast<DomCountedTarget*>(target);
        if (counted->handlerSet != nullptr)
            counted->handlerSet(counted, handler);
    }
    DomEventHandlerEntry* entry = findHandler(target->listeners, handler);
    if (callback == nullptr || callback->invoke == nullptr) {
        // html/#deactivate-an-event-handler
        if (entry == nullptr)
            return;
        releaseHandler(entry);
        if (entry->listening) {
            PrDomEventListener listener = handlerListener(target);
            domListenerRemove(target, domEventHandlerTypeFor(target, handler), &listener, false);
        }
        entry->listening = false;
        return;
    }
    if (callback->retain != nullptr)
        callback->retain(callback->context);
    entry = entryOf(target, handler);
    releaseHandler(entry);
    entry->value = *callback;
    activate(target, entry);
}

void domSetEventHandlerRaw(PrDomEventTarget* target, PrDomEventHandler handler, PrStringView text, PrDomElement* element) {
    DomEventHandlerEntry* entry = entryOf(target, handler);
    releaseHandler(entry);
    entry->raw = prRawStringCopy(text);
    entry->element = element;
    activate(target, entry);
}

} // namespace pr_impl
