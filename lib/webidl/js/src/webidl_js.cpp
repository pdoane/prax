// DOMException and QuotaExceededError in lib/js. An exception's handle is a DomException that its wrapper owns, and
// frees with it. Both are serializable: an exception's copy has its name and message, and its quota and requested
// amount.
//
// webidl - https://webidl.spec.whatwg.org/#idl-DOMException

#include "pr/webidl_js.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/js_class.h"
#include "pr/js_serialize.h"
#include "pr/raw_string.h"
#include "pr/webidl.h"

namespace pr_impl {

namespace {

// webidl/#idl-DOMException: a name and a message. The code is derived from the name. A QuotaExceededError
// (webidl/#quotaexceedederror) also has a quota and a requested amount, each NaN for null, as every other exception's
// are.
struct DomException {
    PrRawString name;
    PrRawString message;
    double quota;
    double requested;
    PrRawString stack;          // the stack that its wrapper was given, which its serialization keeps
    bool quotaError;            // its wrapper is a QuotaExceededError's
};

DomException* exceptionOf(void* handle) {
    return static_cast<DomException*>(handle);
}

void exceptionFree(void* handle) {
    DomException* exception = exceptionOf(handle);
    prRawStringReset(&exception->name);
    prRawStringReset(&exception->message);
    prRawStringReset(&exception->stack);
    prMemoryFree(exception);
}

bool serializeException(PrJsRealm* realm, void* handle, PrJsSerialWriter* writer);
bool deserializeException(PrJsRealm* realm, PrJsSerialReader* reader, PrJsValue* out);

constexpr PrJsHostClass kDomExceptionClass = {
    .name = "DOMException",
    .releaseFn = exceptionFree,
    .serializeFn = serializeException,
    .deserializeFn = deserializeException,
};

constexpr PrJsHostClass kQuotaExceededErrorClass = {
    .name = "QuotaExceededError",
    .parent = &kDomExceptionClass,
    .releaseFn = exceptionFree,
    .serializeFn = serializeException,
    .deserializeFn = deserializeException,
};

// The legacy codes, which the interface object and its prototype both name (webidl/#dfn-error-names-table).
struct Code {
    PrStringView constant;
    uint16_t value;
};
constexpr Code kCodes[] = {
    {"INDEX_SIZE_ERR", 1}, {"DOMSTRING_SIZE_ERR", 2}, {"HIERARCHY_REQUEST_ERR", 3}, {"WRONG_DOCUMENT_ERR", 4},
    {"INVALID_CHARACTER_ERR", 5}, {"NO_DATA_ALLOWED_ERR", 6}, {"NO_MODIFICATION_ALLOWED_ERR", 7},
    {"NOT_FOUND_ERR", 8}, {"NOT_SUPPORTED_ERR", 9}, {"INUSE_ATTRIBUTE_ERR", 10}, {"INVALID_STATE_ERR", 11},
    {"SYNTAX_ERR", 12}, {"INVALID_MODIFICATION_ERR", 13}, {"NAMESPACE_ERR", 14}, {"INVALID_ACCESS_ERR", 15},
    {"VALIDATION_ERR", 16}, {"TYPE_MISMATCH_ERR", 17}, {"SECURITY_ERR", 18}, {"NETWORK_ERR", 19},
    {"ABORT_ERR", 20}, {"URL_MISMATCH_ERR", 21}, {"QUOTA_EXCEEDED_ERR", 22}, {"TIMEOUT_ERR", 23},
    {"INVALID_NODE_TYPE_ERR", 24}, {"DATA_CLONE_ERR", 25},
};

// A new exception of the realm, a QuotaExceededError's or a DOMException's, whatever its name: the DOMException
// constructor makes a DOMException of any name, and a host's exception of QuotaExceededError's name is one.
PrJsObject* create(PrJsRealm* realm, bool quotaError, PrStringView name, PrStringView message, double quota,
        double requested) {
    DomException* exception = allocZeroed<DomException>();
    *exception = {
        .name = prRawStringCopy(name),
        .message = prRawStringCopy(message),
        .quota = quota,
        .requested = requested,
        .stack = prRawStringNull(),
        .quotaError = quotaError,
    };
    PrJsObject* wrapper = prJsWrap(realm, quotaError ? &kQuotaExceededErrorClass : &kDomExceptionClass, exception);
    // A DOMException has a stack as an Error does, named as its toString names it.
    PrRawString header = prRawStringCopy(name);
    if (message.size != 0) {
        prRawStringAppend(&header, ": ");
        prRawStringAppend(&header, message);
    }
    prJsObjectDefineStack(realm, wrapper, prRawStringView(&header));
    prRawStringReset(&header);
    exception->stack = prRawStringCopy(prJsObjectStack(prJsRealmHeap(realm), wrapper));
    return wrapper;
}

// The serialization steps (webidl/#idl-DOMException): whether it is a QuotaExceededError, the name, the message, and
// the quota and requested amount.
bool serializeException(PrJsRealm* realm, void* handle, PrJsSerialWriter* writer) {
    (void)realm;
    DomException* exception = exceptionOf(handle);
    prJsSerialWriteU32(writer, exception->quotaError ? 1 : 0);
    prJsSerialWriteText(writer, prRawStringView(&exception->name));
    prJsSerialWriteText(writer, prRawStringView(&exception->message));
    prJsSerialWriteF64(writer, exception->quota);
    prJsSerialWriteF64(writer, exception->requested);
    prJsSerialWriteText(writer, prRawStringView(&exception->stack));
    return true;
}

bool deserializeException(PrJsRealm* realm, PrJsSerialReader* reader, PrJsValue* out) {
    uint32_t quotaError = 0;
    PrStringView name = {};
    PrStringView message = {};
    double quota = 0;
    double requested = 0;
    PrStringView stack = {};
    bool read = prJsSerialReadU32(reader, &quotaError) && prJsSerialReadText(reader, &name) &&
        prJsSerialReadText(reader, &message) && prJsSerialReadF64(reader, &quota) &&
        prJsSerialReadF64(reader, &requested) && prJsSerialReadText(reader, &stack);
    if (!read)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The serialized DOMException is truncated");
    // The copy keeps the original's stack, in place of its own.
    PrJsObject* copy = create(realm, quotaError != 0, name, message, quota, requested);
    prJsObjectSetStack(prJsRealmHeap(realm), copy, stack);
    DomException* exception = exceptionOf(prJsWrapperHandle(copy));
    prRawStringReset(&exception->stack);
    exception->stack = prRawStringCopy(stack);
    *out = prJsObjectValue(copy);
    return true;
}

DomException* PR_NULLABLE thisException(PrJsCall* call, const PrJsHostClass* hostClass = &kDomExceptionClass) {
    return static_cast<DomException*>(prJsCallThisHandle(call, hostClass));
}

// The message argument of either constructor, "" where it is not given.
bool readMessage(PrJsRealm* realm, PrJsValue value, PrStringView* out) {
    *out = "";
    return prJsValueIsUndefined(value) || prJsValueToString(realm, value, out);
}

// webidl/#dom-domexception-domexception: (message = "", name = "Error").
bool construct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "DOMException must be called with new");
    PrStringView message = "";
    PrStringView name = "Error";
    bool ok = readMessage(realm, prJsCallArg(call, 0), &message) &&
        (prJsValueIsUndefined(prJsCallArg(call, 1)) || prJsValueToString(realm, prJsCallArg(call, 1), &name));
    if (ok)
        prJsCallReturn(call, prJsObjectValue(create(realm, false, name, message, kPrF64Nan, kPrF64Nan)));
    return ok;
}

// A member of QuotaExceededErrorOptions, a double, which must be finite (webidl/#js-double), and stays NaN where it is
// not given.
bool readQuotaMember(PrJsRealm* realm, PrJsValue options, PrStringView name, double* out) {
    PrJsValue value = prJsUndefined();
    if (!prJsValueProperty(realm, options, name, &value))
        return false;
    if (prJsValueIsUndefined(value))
        return true;
    if (!prJsValueToNumber(realm, value, out))
        return false;
    if (!prF64IsFinite(*out))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "A quota or a requested amount is not finite");
    return true;
}

// webidl/#dom-quotaexceedederror-quotaexceedederror: (message = "", options = {}).
bool constructQuota(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "QuotaExceededError must be called with new");
    PrStringView message = "";
    double quota = kPrF64Nan;
    double requested = kPrF64Nan;
    // The arguments convert in order: the message, then the options (webidl/#es-overloads).
    if (!readMessage(realm, prJsCallArg(call, 0), &message))
        return false;
    PrJsValue options = prJsCallArg(call, 1);
    bool given = !prJsValueIsUndefined(options) && !prJsValueIsNull(options);
    if (given && prJsValueObject(options) == nullptr)
        return prJsThrowError(realm, PrJsErrorKind_TypeError, "The options are not a dictionary");
    if (given && (!readQuotaMember(realm, options, "quota", &quota) ||
            !readQuotaMember(realm, options, "requested", &requested)))
        return false;
    if (quota < 0 || requested < 0)
        return prJsThrowError(realm, PrJsErrorKind_RangeError, "A quota or a requested amount is negative");
    if (requested < quota)
        return prJsThrowError(realm, PrJsErrorKind_RangeError, "The requested amount is less than the quota");
    return prJsCallReturn(call, prJsObjectValue(create(realm, true, "QuotaExceededError", message, quota, requested)));
}

bool nameGetter(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    DomException* exception = thisException(call);
    if (exception == nullptr)
        return false;
    return prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), prRawStringView(&exception->name)));
}

bool messageGetter(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    DomException* exception = thisException(call);
    if (exception == nullptr)
        return false;
    return prJsCallReturn(call, prJsString(prJsRealmHeap(prJsCallRealm(call)), prRawStringView(&exception->message)));
}

bool codeGetter(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    DomException* exception = thisException(call);
    if (exception == nullptr)
        return false;
    return prJsCallReturn(call, prJsNumber(prWebIdlErrorCode(prRawStringView(&exception->name))));
}

// The quota and requested getters (webidl/#dom-quotaexceedederror-quota), null for NaN.
template <double DomException::*Member>
bool quotaGetter(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    DomException* exception = thisException(call, &kQuotaExceededErrorClass);
    if (exception == nullptr)
        return false;
    double value = exception->*Member;
    return prJsCallReturn(call, prF64IsNan(value) ? prJsNull() : prJsNumber(value));
}

// DOMException's members: its attributes on the prototype, and its legacy codes on the interface object and the
// prototype both (webidl/#dfn-error-names-table).
constexpr PrJsMember accessor(PrStringView name, PrJsNativeFn getter) {
    return {
        .kind = PrJsMemberKind_Accessor,
        .attributes = PrJsAttribute_Enumerable | PrJsAttribute_Configurable,
        .place = PrJsMemberPlace_Prototype,
        .name = name,
        .function = getter,
    };
}

constexpr PrJsMember constant(const Code& code) {
    return {
        .kind = PrJsMemberKind_Number,
        .attributes = PrJsAttribute_Enumerable,
        .place = PrJsMemberPlace_Both,
        .name = code.constant,
        .number = double(code.value),
    };
}

struct ExceptionMembers {
    PrJsMember items[3 + countOf(kCodes)];
};

constexpr ExceptionMembers exceptionMembers() {
    ExceptionMembers members = {};
    members.items[0] = accessor("name", nameGetter);
    members.items[1] = accessor("message", messageGetter);
    members.items[2] = accessor("code", codeGetter);
    for (size_t i = 0; i < countOf(kCodes); ++i)
        members.items[3 + i] = constant(kCodes[i]);
    return members;
}

constexpr ExceptionMembers kExceptionMembers = exceptionMembers();

constexpr PrJsMember kQuotaMembers[] = {
    accessor("quota", quotaGetter<&DomException::quota>),
    accessor("requested", quotaGetter<&DomException::requested>),
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prWebIdlJsBind(PrJsRealm* realm) {
    const PrJsClassDesc exception = {
        .name = "DOMException",
        .hostClass = &kDomExceptionClass,
        .constructor = construct,
        .members = kExceptionMembers.items,
        .memberCount = countOf(kExceptionMembers.items),
        .flags = PrJsClassFlag_ErrorPrototype,
    };
    prJsRealmDefineClass(realm, &exception, nullptr);
    // QuotaExceededError inherits DOMException, its interface object DOMException's.
    const PrJsClassDesc quota = {
        .name = "QuotaExceededError",
        .parent = "DOMException",
        .hostClass = &kQuotaExceededErrorClass,
        .constructor = constructQuota,
        .members = kQuotaMembers,
        .memberCount = countOf(kQuotaMembers),
    };
    prJsRealmDefineClass(realm, &quota, nullptr);
}

PrJsValue prWebIdlJsDomException(PrJsRealm* realm, PrStringView name, PrStringView message) {
    return prJsObjectValue(create(realm, name == "QuotaExceededError", name, message, kPrF64Nan, kPrF64Nan));
}

bool prWebIdlJsThrow(PrJsRealm* realm, PrStringView name, PrStringView message) {
    return prJsThrow(prJsRealmHeap(realm), prWebIdlJsDomException(realm, name, message));
}

bool prWebIdlJsThrowQuotaExceeded(PrJsRealm* realm, PrStringView message, double quota, double requested) {
    return prJsThrow(prJsRealmHeap(realm),
        prJsObjectValue(create(realm, true, "QuotaExceededError", message, quota, requested)));
}
