// Messaging in lib/js (html_message_js.h). A message is serialized (pr/js_serialize.h) with the ports of its transfer
// list, which lib/js keeps by their place in the list: once the serialization succeeds, each port is transferred
// (prHtmlMessagePortTransfer), and the ports that a message carries are adopted by the window that reads it, and stand
// for the transferred ports in its data.

#include "html/js/src/html_message_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/dom_js_binding.h"
#include "pr/html_message.h"
#include "pr/js_binding.h"
#include "pr/js_serialize.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/webidl_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

// The internal values of a MessageEvent's wrapper: its data, and the frozen array of its ports, each once it is known.
constexpr uint32_t kInternalData = kPrDomJsInternalCount;
constexpr uint32_t kInternalPorts = kPrDomJsInternalCount + 1;

// The internal values of a MessageChannel's wrapper: its ports' wrappers.
constexpr uint32_t kInternalPort1 = 0;
constexpr uint32_t kInternalPort2 = 1;

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

PrHtmlMessagePort* portOf(void* handle) {
    return prHtmlMessagePortQuery(static_cast<PrDomEventTarget*>(handle));
}

PrDomEventTarget* targetOf(PrHtmlMessagePort* port) {
    return prHtmlMessagePortAsEventTarget(port);
}

// The port that a value is the wrapper of, or null.
PrHtmlMessagePort* PR_NULLABLE portFromValue(HtmlJsEngine* engine, PrJsValue value) {
    void* handle = prJsValueHandle(value, &engine->classes[HtmlJsClass_MessagePort]);
    return handle != nullptr ? portOf(handle) : nullptr;
}

PrJsValue portValue(HtmlJsRealm* realm, PrHtmlMessagePort* port) {
    return prJsObjectValue(prDomJsWrap(realm->dom, targetOf(port)));
}

// ---------------------------------------------------------------------------------------------------------------------
// The classes

// Returns true if the port belongs to a window that is open.
bool inOpenWindow(PrHtmlMessagePort* port) {
    PrHtmlWindow* window = prHtmlMessagePortWindow(port);
    return window != nullptr && !prHtmlWindowIsClosed(window);
}

// An entangled pair of ports lives as one (html/#message-ports): script that reaches either port can send to the other,
// whose listeners must last. The pair's root is the port of the two at the lower address. It is held while a delivery
// waits at either port, and while the pair is entangled in an open window, as the port's global may hold it
// (html/#ports-and-garbage-collection), since its peer may travel in messages that script cannot reach.
bool pairHeld(const void* root, uint32_t wrappers, const PrJsHeap* heap) {
    (void)wrappers;
    (void)heap;
    PrHtmlMessagePort* port = const_cast<PrHtmlMessagePort*>(static_cast<const PrHtmlMessagePort*>(root));
    PrHtmlMessagePort* peer = prHtmlMessagePortPeer(port);
    if (prDomEventTargetHeld(targetOf(port)))
        return true;
    if (peer == nullptr)
        return false;
    return prDomEventTargetHeld(targetOf(peer)) || inOpenWindow(port) || inOpenWindow(peer);
}

constexpr PrJsOpaqueRootKind kPairRoot = {.heldFn = pairHeld};

PrJsOpaqueRoot portRoot(void* handle) {
    PrHtmlMessagePort* port = portOf(handle);
    PrHtmlMessagePort* peer = prHtmlMessagePortPeer(port);
    PrHtmlMessagePort* root = peer != nullptr && uintptr_t(peer) < uintptr_t(port) ? peer : port;
    return {.identity = root, .kind = &kPairRoot};
}

// A port can be transferred until it has been (html/#message-ports:transfer-steps).
bool portTransferable(void* handle) {
    return !prHtmlMessagePortIsDetached(portOf(handle));
}

// A MessageChannel's handle, which holds nothing: its wrapper holds its ports' wrappers.
struct Channel {
    uint8_t unused;
};

void channelRelease(void* handle) {
    prMemoryFree(handle);
}

constexpr PrJsHostClass kChannelClass = {.name = "MessageChannel", .releaseFn = channelRelease};

// ---------------------------------------------------------------------------------------------------------------------
// Serialization with transfer (html/#structuredserializewithtransfer)

// The objects of a transfer list, whose values the current scope keeps.
struct Transfer {
    PrJsRealm* realm;
    RawArray<PrJsValue> objects;
};

bool transferItem(void* PR_NULLABLE context, PrJsValue value) {
    Transfer* transfer = static_cast<Transfer*>(context);
    if (prJsValueObject(value) == nullptr)
        return typeError(transfer->realm, "a transferred value is not an object");
    transfer->objects.push(value);
    return true;
}

// The transfer member of a StructuredSerializeOptions dictionary (html/#structuredserializeoptions), a
// sequence<object>.
bool readTransferOption(PrJsRealm* realm, PrJsValue options, Transfer* out) {
    if (prJsValueIsUndefined(options) || prJsValueIsNull(options))
        return true;
    if (prJsValueObject(options) == nullptr)
        return typeError(realm, "the options are not a dictionary");
    PrJsValue transfer = prJsUndefined();
    if (!prJsValueProperty(realm, options, "transfer", &transfer))
        return false;
    return prJsValueIsUndefined(transfer) || prJsValueSequence(realm, transfer, transferItem, out);
}

// The transfer list of an overloaded postMessage whose argument is a sequence<object>, or else a dictionary of
// `Options` whose transfer member is the list: an object with an iterator is the sequence (webidl/#es-overloads).
bool readTransferArgument(PrJsRealm* realm, PrJsValue argument, Transfer* out, bool* sequence) {
    *sequence = false;
    if (prJsValueObject(argument) != nullptr) {
        PrJsValue method = prJsUndefined();
        if (!prJsValueMethod(realm, argument, PrJsWellKnownSymbol_Iterator, &method))
            return false;
        if (!prJsValueIsUndefined(method)) {
            *sequence = true;
            return prJsValueIterate(realm, argument, method, transferItem, out);
        }
    }
    return readTransferOption(realm, argument, out);
}

// A message that is serialized: its bytes, and the ports that it transfers, each with a reference that the caller hands
// on or releases.
struct Message {
    PrRawString bytes;
    RawArray<PrHtmlMessagePort*> ports;

    void reset() {
        prRawStringReset(&bytes);
        for (uint32_t i = 0; i < ports.count; ++i)
            prDomEventTargetRelease(targetOf(ports.data[i]));
        ports.reset();
    }
};

// Serializes `value` with `transfer`, and transfers its ports. A port cannot transfer itself, as `sender`, the port
// that posts the message, would. Returns false, with a DataCloneError or the exception that script threw pending.
bool serializeMessage(HtmlJsRealm* realm, PrJsRealm* jsRealm, PrJsValue value, const Transfer& transfer,
        PrHtmlMessagePort* PR_NULLABLE sender, Message* out) {
    *out = {.bytes = prRawStringNull(), .ports = {}};
    for (uint32_t i = 0; i < transfer.objects.count; ++i) {
        PrHtmlMessagePort* port = portFromValue(realm->engine, transfer.objects.data[i]);
        if (port != nullptr && port == sender)
            return prWebIdlJsThrow(jsRealm, "DataCloneError", "A port cannot transfer itself");
    }
    if (!htmlJsSerialize(jsRealm, value, transfer.objects.data, transfer.objects.count, &out->bytes))
        return false;
    for (uint32_t i = 0; i < transfer.objects.count; ++i) {
        if (PrHtmlMessagePort* port = portFromValue(realm->engine, transfer.objects.data[i]))
            out->ports.push(prHtmlMessagePortTransfer(port));
    }
    return true;
}

// Adopts ports that a message transferred into the realm's window, and writes their wrappers to `out`
// (html/#message-ports:transfer-receiving-steps). The ports are already the window's if another realm read them first.
void adoptPorts(HtmlJsRealm* realm, PrHtmlMessagePort* PR_NONNULL const* PR_NULLABLE ports, uint32_t count,
        RawArray<PrJsValue>* out) {
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    for (uint32_t i = 0; i < count; ++i) {
        PrHtmlMessagePort* port = ports[i];
        if (prHtmlMessagePortWindow(port) == nullptr && window != nullptr)
            prHtmlMessagePortAdopt(port, window, nullptr, nullptr);
        out->push(portValue(realm, port));
    }
}

PrJsValue frozenArray(PrJsRealm* realm, const RawArray<PrJsValue>& values) {
    PrJsObject* array = prJsObjectCreateArray(realm);
    for (uint32_t i = 0; i < values.count; ++i)
        prJsArrayPush(array, values.data[i]);
    prJsObjectFreeze(realm, array);
    return prJsObjectValue(array);
}

// ---------------------------------------------------------------------------------------------------------------------
// MessageEvent (html/#messageevent)

PrHtmlMessageEvent* PR_NULLABLE thisEvent(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_MessageEvent]);
    return handle != nullptr ? prHtmlMessageEventQuery(static_cast<PrDomEvent*>(handle)) : nullptr;
}

// A string member of MessageEventInit, which is empty when it is missing.
bool readStringMember(PrJsRealm* realm, PrJsValue dictionary, PrStringView name, PrStringView* out) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, dictionary, name, &value))
        return false;
    return prJsValueIsUndefined(value) || prJsValueToString(realm, value, out);
}

// The port of a MessageEventInit's ports, which must be one.
struct PortList {
    HtmlJsRealm* realm;
    PrJsRealm* jsRealm;
    RawArray<PrJsValue> values;
};

bool portItem(void* PR_NULLABLE context, PrJsValue value) {
    PortList* list = static_cast<PortList*>(context);
    if (portFromValue(list->realm->engine, value) == nullptr)
        return typeError(list->jsRealm, "a message event's port is not a MessagePort");
    list->values.push(value);
    return true;
}

// MessageEvent(type, eventInitDict), whose MessageEventInit members are read in the order of their names after
// EventInit's: data, lastEventId, origin, ports and source.
bool messageEventConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(jsRealm, "an event's constructor must be called with new");
    PrStringView type = {};
    PrHtmlMessageEventInit init = prHtmlMessageEventInitDefault();
    PrJsValue dictionary = prJsCallArg(call, 1);
    if (!prJsValueToString(jsRealm, prJsCallArg(call, 0), &type) ||
            !prDomJsEventInitRead(jsRealm, dictionary, &init.event))
        return false;
    PrJsValue data = prJsNull();
    PortList ports = {.realm = realm, .jsRealm = jsRealm, .values = {}};
    bool ok = true;
    if (prJsValueObject(dictionary) != nullptr) {
        PrJsValue source = prJsUndefined();
        PrJsValue given = prJsUndefined();
        ok = prJsValueProperty(jsRealm, dictionary, "data", &data) &&
            readStringMember(jsRealm, dictionary, "lastEventId", &init.lastEventId) &&
            readStringMember(jsRealm, dictionary, "origin", &init.origin) &&
            prJsValueProperty(jsRealm, dictionary, "ports", &given) &&
            (prJsValueIsUndefined(given) || prJsValueSequence(jsRealm, given, portItem, &ports)) &&
            prJsValueProperty(jsRealm, dictionary, "source", &source);
        if (prJsValueIsUndefined(data))
            data = prJsNull();
        // MessageEventSource: a window or a port.
        if (ok && !prJsValueIsUndefined(source) && !prJsValueIsNull(source)) {
            void* window = prJsValueHandle(source, &realm->engine->classes[HtmlJsClass_Window]);
            PrHtmlMessagePort* port = portFromValue(realm->engine, source);
            if (window != nullptr)
                init.source = static_cast<PrDomEventTarget*>(window);
            else if (port != nullptr)
                init.source = targetOf(port);
            else
                ok = typeError(jsRealm, "a message event's source is not a window or a MessagePort");
        }
    }
    if (!ok) {
        ports.values.reset();
        return false;
    }
    PrHtmlMessageEvent* event = prHtmlMessageEventCreate(type, &init);
    PrJsObject* wrapper = prJsWrap(jsRealm, &realm->engine->classes[HtmlJsClass_MessageEvent],
        prHtmlMessageEventAsEvent(event));
    prDomEventRelease(prHtmlMessageEventAsEvent(event));
    prJsWrapperSetInternal(wrapper, kInternalData, data);
    prJsWrapperSetInternal(wrapper, kInternalPorts, frozenArray(jsRealm, ports.values));
    ports.values.reset();
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

// The ports of an event, which a message transferred and the realm adopts the first time it reads them, or which the
// event was created with. Writes their wrappers to `values` too.
PrJsValue eventPorts(PrJsObject* wrapper, PrHtmlMessageEvent* event, RawArray<PrJsValue>* values) {
    PrJsRealm* jsRealm = prJsWrapperRealm(wrapper);
    HtmlJsRealm* realm = htmlJsRealmOf(jsRealm);
    PR_ASSERT(realm != nullptr);
    PrJsValue ports = prJsWrapperInternal(wrapper, kInternalPorts);
    if (!prJsValueIsUndefined(ports)) {
        uint32_t count = prHtmlMessageEventPortCount(event);
        for (uint32_t i = 0; i < count; ++i)
            values->push(portValue(realm, prHtmlMessageEventPort(event, i)));
        return ports;
    }
    RawArray<PrHtmlMessagePort*> carried{};
    for (uint32_t i = 0; i < prHtmlMessageEventPortCount(event); ++i)
        carried.push(prHtmlMessageEventPort(event, i));
    adoptPorts(realm, carried.data, carried.count, values);
    carried.reset();
    ports = frozenArray(jsRealm, *values);
    prJsWrapperSetInternal(wrapper, kInternalPorts, ports);
    return ports;
}

// data: the value that the event was created with, or the message that it carries, deserialized once in the event's
// realm, the target's (html/#message-port-post-message-steps), with the ports that it transferred.
bool messageEventData(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlMessageEvent* event = thisEvent(realm, call);
    if (event == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    PrJsValue data = prJsWrapperInternal(wrapper, kInternalData);
    if (!prJsValueIsUndefined(data))
        return prJsCallReturn(call, data);
    PrStringView bytes = prHtmlMessageEventSerializedData(event);
    if (bytes.data == nullptr)
        return prJsCallReturn(call, prJsNull());
    RawArray<PrJsValue> ports{};
    eventPorts(wrapper, event, &ports);
    bool ok = prJsDeserialize(prJsWrapperRealm(wrapper), bytes, ports.data, ports.count, &data);
    ports.reset();
    if (!ok)
        return false;
    prJsWrapperSetInternal(wrapper, kInternalData, data);
    return prJsCallReturn(call, data);
}

bool messageEventPorts(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlMessageEvent* event = thisEvent(realm, call);
    if (event == nullptr)
        return false;
    RawArray<PrJsValue> values{};
    PrJsValue ports = eventPorts(prJsCallThisWrapper(call), event, &values);
    values.reset();
    return prJsCallReturn(call, ports);
}

template <PrStringView (*Get)(const PrHtmlMessageEvent*)>
bool messageEventString(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMessageEvent* event = thisEvent(realmOf(context), call);
    if (event == nullptr)
        return false;
    PrStringView value = Get(event);
    return prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), value));
}

// source: the window, as script of this realm sees it, or the port that sent the message, or null.
bool messageEventSource(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlMessageEvent* event = thisEvent(realm, call);
    if (event == nullptr)
        return false;
    PrDomEventTarget* source = prHtmlMessageEventSource(event);
    if (source == nullptr)
        return prJsCallReturn(call, prJsNull());
    if (PrHtmlWindow* window = prHtmlWindowQuery(source))
        return prJsCallReturn(call, htmlJsWindowValue(realm, window));
    return prJsCallReturn(call, prJsObjectValue(prDomJsWrap(realm->dom, source)));
}

constexpr PrJsMember kMessageEventMembers[] = {
    jsAttribute("data", messageEventData),
    jsAttribute("origin", messageEventString<prHtmlMessageEventOrigin>),
    jsAttribute("lastEventId", messageEventString<prHtmlMessageEventLastEventId>),
    jsAttribute("source", messageEventSource),
    jsAttribute("ports", messageEventPorts),
};

// ---------------------------------------------------------------------------------------------------------------------
// MessageChannel (html/#message-channels) and MessagePort (html/#message-ports)

bool channelConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(jsRealm, "MessageChannel must be called with new");
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    if (window == nullptr)
        return typeError(jsRealm, "MessageChannel needs a window");
    PrHtmlMessagePort* first = nullptr;
    PrHtmlMessagePort* second = nullptr;
    prHtmlMessagePortCreatePair(window, nullptr, nullptr, &first, &second);
    PrJsValue port1 = portValue(realm, first);
    PrJsValue port2 = portValue(realm, second);
    prDomEventTargetRelease(targetOf(first));
    prDomEventTargetRelease(targetOf(second));
    PrJsObject* wrapper = prJsWrap(jsRealm, &kChannelClass, allocZeroed<Channel>());
    prJsWrapperSetInternal(wrapper, kInternalPort1, port1);
    prJsWrapperSetInternal(wrapper, kInternalPort2, port2);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

template <uint32_t Internal>
bool channelPort(void* PR_NULLABLE, PrJsCall* call) {
    if (prJsCallThisHandle(call, &kChannelClass) == nullptr)
        return false;
    return prJsCallReturn(call, prJsWrapperInternal(prJsCallThisWrapper(call), Internal));
}

constexpr PrJsMember kChannelMembers[] = {
    jsAttribute("port1", channelPort<kInternalPort1>),
    jsAttribute("port2", channelPort<kInternalPort2>),
};

PrHtmlMessagePort* PR_NULLABLE thisPort(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_MessagePort]);
    return handle != nullptr ? portOf(handle) : nullptr;
}

// postMessage(message, transfer) and postMessage(message, options) (html/#dom-messageport-postmessage).
bool portPostMessage(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlMessagePort* port = thisPort(realm, call);
    if (port == nullptr)
        return false;
    Transfer transfer = {.realm = jsRealm, .objects = {}};
    bool sequence = false;
    Message message = {};
    bool ok = readTransferArgument(jsRealm, prJsCallArg(call, 1), &transfer, &sequence) &&
        serializeMessage(realm, jsRealm, prJsCallArg(call, 0), transfer, port, &message);
    transfer.objects.reset();
    if (ok) {
        // The port takes the message's references to its ports.
        prHtmlMessagePortPostMessage(port, prRawStringView(&message.bytes), message.ports.data, message.ports.count);
        message.ports.count = 0;
    }
    message.reset();
    return ok;
}

bool portStart(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMessagePort* port = thisPort(realmOf(context), call);
    if (port == nullptr)
        return false;
    prHtmlMessagePortStart(port);
    return true;
}

bool portClose(void* PR_NULLABLE context, PrJsCall* call) {
    PrHtmlMessagePort* port = thisPort(realmOf(context), call);
    if (port == nullptr)
        return false;
    prHtmlMessagePortClose(port);
    return true;
}

constexpr PrJsMember kPortMembers[] = {
    jsOperation("postMessage", 1, portPostMessage),
    jsOperation("start", 0, portStart),
    jsOperation("close", 0, portClose),
};

// ---------------------------------------------------------------------------------------------------------------------
// The window's members

// Posts the call's message to `window`, from the window of the incumbent realm.
bool postMessageTo(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window) {
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* source = htmlJsIncumbentWindow(realm->engine, call);
    if (source == nullptr)
        return typeError(jsRealm, "postMessage needs the window of a script");
    // The second argument is the dictionary for undefined, null or an object, and otherwise the target origin
    // (webidl/#es-overloads).
    PrJsValue second = prJsCallArg(call, 1);
    PrStringView targetOrigin = "/";
    Transfer transfer = {.realm = jsRealm, .objects = {}};
    bool ok = true;
    if (prJsValueIsUndefined(second) || prJsValueIsNull(second) || prJsValueObject(second) != nullptr) {
        // The dictionary's inherited transfer comes before its own targetOrigin (webidl/#es-dictionary).
        ok = readTransferOption(jsRealm, second, &transfer);
        PrJsValue origin = prJsUndefined();
        if (ok && prJsValueObject(second) != nullptr) {
            ok = prJsValueProperty(jsRealm, second, "targetOrigin", &origin) &&
                (prJsValueIsUndefined(origin) || prJsValueToString(jsRealm, origin, &targetOrigin));
        }
    } else {
        PrJsValue third = prJsCallArg(call, 2);
        ok = prJsValueToString(jsRealm, second, &targetOrigin) &&
            (prJsValueIsUndefined(third) || prJsValueSequence(jsRealm, third, transferItem, &transfer));
    }
    // A target origin that is no URL throws before the message is serialized, which would transfer its objects.
    if (ok && !prHtmlTargetOriginIsValid(targetOrigin)) {
        transfer.objects.reset();
        return prWebIdlJsThrow(jsRealm, "SyntaxError", "The target origin is not a URL");
    }
    Message message = {};
    ok = ok && serializeMessage(realm, jsRealm, prJsCallArg(call, 0), transfer, nullptr, &message);
    transfer.objects.reset();
    if (!ok) {
        message.reset();
        return false;
    }
    RawArray<PrDomEventTarget*> ports{};
    for (uint32_t i = 0; i < message.ports.count; ++i)
        ports.push(targetOf(message.ports.data[i]));
    PrStatus status = prHtmlWindowPostMessage(window, source, prRawStringView(&message.bytes), ports.data, ports.count,
        targetOrigin);
    ports.reset();
    // The window takes the message's references to its ports once it accepts the message.
    if (status == PrStatus_Ok)
        message.ports.count = 0;
    message.reset();
    if (status != PrStatus_Ok)
        return prWebIdlJsThrow(jsRealm, "SyntaxError", "The target origin is not a URL");
    return true;
}

// postMessage(message, targetOrigin, transfer) and postMessage(message, options) (html/#dom-window-postmessage): the
// source is the window of the incumbent realm. A target origin that is not "*", "/" or a URL throws a SyntaxError.
bool windowPostMessage(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrHtmlWindow* window = htmlJsThisWindow(realm, call);
    return window != nullptr && postMessageTo(realm, call, window);
}

// structuredClone(value, options) (html/#dom-structuredclone): a copy of the value in this realm, into which the
// options' transfer moves.
bool windowStructuredClone(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    if (htmlJsThisWindow(realm, call) == nullptr)
        return false;
    Transfer transfer = {.realm = jsRealm, .objects = {}};
    Message message = {};
    bool ok = readTransferOption(jsRealm, prJsCallArg(call, 1), &transfer) &&
        serializeMessage(realm, jsRealm, prJsCallArg(call, 0), transfer, nullptr, &message);
    transfer.objects.reset();
    PrJsValue copy = prJsUndefined();
    if (ok) {
        RawArray<PrJsValue> ports{};
        adoptPorts(realm, message.ports.data, message.ports.count, &ports);
        ok = prJsDeserialize(jsRealm, prRawStringView(&message.bytes), ports.data, ports.count, &copy);
        ports.reset();
    }
    message.reset();
    return ok && prJsCallReturn(call, copy);
}

constexpr PrJsMember kWindowMembers[] = {
    jsOperation("postMessage", 1, windowPostMessage, PrJsMemberFlag_CrossOrigin),
    jsOperation("structuredClone", 1, windowStructuredClone),
};

} // namespace

void htmlJsMessageClasses(HtmlJsEngine* engine) {
    PrJsHostClass* port = &engine->classes[HtmlJsClass_MessagePort];
    port->rootFn = portRoot;
    port->transferableFn = portTransferable;
}

void htmlJsDefineMessaging(HtmlJsRealm* realm) {
    PrJsRealm* jsRealm = realm->realm;
    const PrJsClassDesc classes[] = {
        {
            .name = "MessageEvent",
            .parent = "Event",
            .hostClass = &realm->engine->classes[HtmlJsClass_MessageEvent],
            .constructor = messageEventConstruct,
            .length = 1,
            .members = kMessageEventMembers,
            .memberCount = countOf(kMessageEventMembers),
        },
        {
            .name = "MessagePort",
            .parent = "EventTarget",
            .hostClass = &realm->engine->classes[HtmlJsClass_MessagePort],
            .members = kPortMembers,
            .memberCount = countOf(kPortMembers),
        },
        {
            .name = "MessageChannel",
            .hostClass = &kChannelClass,
            .constructor = channelConstruct,
            .members = kChannelMembers,
            .memberCount = countOf(kChannelMembers),
        },
    };
    for (const PrJsClassDesc& desc : classes)
        prJsRealmDefineClass(jsRealm, &desc, realm);
    // Setting onmessage starts the port, which the port itself does (prHtmlMessagePortStart).
    const PrDomEventHandler handlers[] = {PrDomEventHandler_onmessage, PrDomEventHandler_onmessageerror};
    prDomJsDefineEventHandlers(realm->dom, "MessagePort", handlers, countOf(handlers));
    prJsRealmExtendClass(jsRealm, "Window", kWindowMembers, countOf(kWindowMembers), realm);
}

bool htmlJsWindowPostMessage(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window) {
    return postMessageTo(realm, call, window);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
