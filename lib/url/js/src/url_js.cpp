// URL and URLSearchParams in lib/js (pr/url_js.h). A URL's wrapper owns its URL. A URLSearchParams that script makes
// owns its list, and the list of a URL's searchParams belongs to the URL: its wrapper holds no reference, and lives by
// the URL's root, which the URL's wrapper keeps the list's wrapper for ([SameObject]), so the two live and die
// together.

#include "pr/url_js.h"

#include "pr/count_of.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/webidl_js_binding.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal value of a URL's wrapper: its searchParams.
constexpr uint32_t kInternalSearchParams = 0;

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

PrJsValue text(PrJsRealm* realm, PrStringView value) {
    return prJsString(prJsRealmHeap(realm), value);
}

PrJsValue takeText(PrJsRealm* realm, PrRawString value) {
    PrJsValue string = text(realm, prRawStringView(&value));
    prRawStringReset(&value);
    return string;
}

// ---------------------------------------------------------------------------------------------------------------------
// URLSearchParams (url/#interface-urlsearchparams), a pair iterable of USVStrings

PrUrlSearchParams* paramsOf(void* handle) {
    return static_cast<PrUrlSearchParams*>(handle);
}

bool paramsPair(PrJsRealm* realm, void* handle, uint32_t index, PrJsValue* key, PrJsValue* value) {
    PrUrlSearchParams* params = paramsOf(handle);
    if (index >= prUrlSearchParamsSize(params))
        return false;
    *key = text(realm, prUrlSearchParamsNameAt(params, index));
    *value = text(realm, prUrlSearchParamsValueAt(params, index));
    return true;
}

// A list that script makes, which its wrapper owns.
constexpr PrJsHostClass kParamsClass = {
    .name = "URLSearchParams",
    .releaseFn = [](void* handle) { prUrlSearchParamsDestroy(paramsOf(handle)); },
    .pairFn = paramsPair,
};

// A URL's list, which lives by the URL's root.
constexpr PrJsHostClass kUrlParamsClass = {
    .name = "URLSearchParams",
    .parent = &kParamsClass,
    .releaseFn = [](void*) {},
    .rootFn = [](void* handle) {
        return PrJsOpaqueRoot{.identity = prUrlSearchParamsUrl(paramsOf(handle)), .kind = nullptr};
    },
};

PrUrlSearchParams* PR_NULLABLE thisParams(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kParamsClass);
    return handle != nullptr ? paramsOf(handle) : nullptr;
}

// The (sequence<sequence<USVString>> or record<USVString, USVString> or USVString) init of
// url/#dom-urlsearchparams-urlsearchparams, converted in full before any of it is used.
struct ParamsInit {
    PrJsRealm* realm;
    RawArray<PrStringView> names;
    RawArray<PrStringView> values;
    PrStringView query;
    PrStringView key;       // the record form's key whose value is next
    HashIndex keys;         // the record form's names by their text, which a key that repeats one finds at once
    bool paired;            // false once a pair of the sequence form does not hold exactly two strings

    void reset() {
        names.reset();
        values.reset();
        keys.reset();
    }
};

// One sequence<USVString> of the sequence form.
bool readPair(void* PR_NULLABLE data, PrJsValue pair) {
    struct Pair {
        ParamsInit* init;
        PrStringView items[2];
        uint32_t count;
    };
    Pair read = {.init = static_cast<ParamsInit*>(data), .items = {}, .count = 0};
    auto item = [](void* PR_NULLABLE context, PrJsValue value) {
        Pair* at = static_cast<Pair*>(context);
        PrStringView string = {};
        if (!webIdlJsToUsvString(at->init->realm, value, &string))
            return false;
        if (at->count < 2)
            at->items[at->count] = string;
        ++at->count;
        return true;
    };
    if (!prJsValueSequence(read.init->realm, pair, item, &read))
        return false;
    read.init->paired = read.init->paired && read.count == 2;
    read.init->names.push(read.items[0]);
    read.init->values.push(read.items[1]);
    return true;
}

// The record form (webidl/#js-record): the object's own enumerable string keys. A later key that is the same USVString
// as an earlier one replaces its value, so keys that differ only in their lone surrogates are one key.
bool readRecord(ParamsInit* init, PrJsValue record) {
    auto key = [](void* PR_NULLABLE context, PrJsValue name) {
        ParamsInit* init = static_cast<ParamsInit*>(context);
        return webIdlJsToUsvString(init->realm, name, &init->key);
    };
    auto value = [](void* PR_NULLABLE context, PrJsValue item) {
        ParamsInit* init = static_cast<ParamsInit*>(context);
        PrStringView string = {};
        if (!webIdlJsToUsvString(init->realm, item, &string))
            return false;
        uint32_t hash = uint32_t(prHashString(init->key, 0));
        uint32_t found = init->keys.find(hash, [&](uint32_t at) { return init->names.data[at] == init->key; });
        if (found != kHashMissing) {
            init->values.data[found] = string;
            return true;
        }
        init->keys.insert(hash, init->names.count);
        init->names.push(init->key);
        init->values.push(string);
        return true;
    };
    return prJsValueRecord(init->realm, record, key, value, init);
}

bool readInit(ParamsInit* init, PrJsValue value) {
    if (prJsValueIsUndefined(value))
        return true;
    if (prJsValueObject(value) == nullptr)
        return webIdlJsToUsvString(init->realm, value, &init->query);
    PrJsValue method = prJsUndefined();
    if (!prJsValueMethod(init->realm, value, PrJsWellKnownSymbol_Iterator, &method))
        return false;
    if (prJsValueIsUndefined(method))
        return readRecord(init, value);
    // The initializer checks each pair once all are converted.
    return prJsValueIterate(init->realm, value, method, readPair, init) &&
        (init->paired || typeError(init->realm, "A pair must hold exactly two strings"));
}

// url/#dom-urlsearchparams-urlsearchparams
bool paramsConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "URLSearchParams must be called with new");
    ParamsInit init = {.realm = realm, .names = {}, .values = {}, .query = {}, .key = {}, .paired = true};
    if (!readInit(&init, prJsCallArg(call, 0))) {
        init.reset();
        return false;
    }
    PrUrlSearchParams* params = prUrlSearchParamsCreate();
    PrStringView query = init.query;
    if (query.size != 0 && query.data[0] == '?')
        query = {query.data + 1, query.size - 1};
    prUrlSearchParamsParse(params, query);
    for (uint32_t i = 0; i < init.names.count; ++i)
        prUrlSearchParamsAppend(params, init.names.data[i], init.values.data[i]);
    init.reset();
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm, &kParamsClass, params)));
}

// The name and, for the methods that take one, the value, as USVStrings. A value that is not given is the null view, as
// delete and has take it (url/#dom-urlsearchparams-delete).
template <typename Steps>
bool withNameValue(PrJsCall* call, bool takesValue, Steps steps) {
    PrJsRealm* realm = prJsCallRealm(call);
    PrUrlSearchParams* params = thisParams(call);
    if (params == nullptr)
        return false;
    PrStringView name = {};
    PrStringView value = {};
    if (!webIdlJsToUsvString(realm, prJsCallArg(call, 0), &name) ||
            (takesValue && !prJsValueIsUndefined(prJsCallArg(call, 1)) &&
                !webIdlJsToUsvString(realm, prJsCallArg(call, 1), &value)))
        return false;
    return steps(realm, params, name, value);
}

bool paramsSize(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrUrlSearchParams* params = thisParams(call);
    return params != nullptr && prJsCallReturn(call, prJsNumber(prUrlSearchParamsSize(params)));
}

bool paramsAppend(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return withNameValue(call, true, [](PrJsRealm*, PrUrlSearchParams* params, PrStringView name, PrStringView value) {
        prUrlSearchParamsAppend(params, name, value.data != nullptr ? value : PrStringView{""});
        return true;
    });
}

bool paramsDelete(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return withNameValue(call, true, [](PrJsRealm*, PrUrlSearchParams* params, PrStringView name, PrStringView value) {
        prUrlSearchParamsDelete(params, name, value);
        return true;
    });
}

bool paramsGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return withNameValue(call, false, [call](PrJsRealm* realm, PrUrlSearchParams* params, PrStringView name,
        PrStringView) {
            PrStringView value = prUrlSearchParamsGet(params, name);
            return prJsCallReturn(call, value.data != nullptr ? text(realm, value) : prJsNull());
        });
}

bool paramsGetAll(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return withNameValue(call, false, [call](PrJsRealm* realm, PrUrlSearchParams* params, PrStringView name,
        PrStringView) {
            PrJsObject* all = prJsObjectCreateArray(realm);
            for (uint32_t i = 0; i < prUrlSearchParamsSize(params); ++i) {
                if (prUrlSearchParamsNameAt(params, i) == name)
                    prJsArrayPush(all, text(realm, prUrlSearchParamsValueAt(params, i)));
            }
            return prJsCallReturn(call, prJsObjectValue(all));
        });
}

bool paramsHas(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return withNameValue(call, true, [call](PrJsRealm*, PrUrlSearchParams* params, PrStringView name, PrStringView value) {
        return prJsCallReturn(call, prJsBool(prUrlSearchParamsHas(params, name, value)));
    });
}

bool paramsSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return withNameValue(call, true, [](PrJsRealm*, PrUrlSearchParams* params, PrStringView name, PrStringView value) {
        prUrlSearchParamsSet(params, name, value.data != nullptr ? value : PrStringView{""});
        return true;
    });
}

bool paramsSort(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrUrlSearchParams* params = thisParams(call);
    if (params == nullptr)
        return false;
    prUrlSearchParamsSort(params);
    return true;
}

bool paramsToString(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrUrlSearchParams* params = thisParams(call);
    if (params == nullptr)
        return false;
    return prJsCallReturn(call, takeText(prJsCallRealm(call), prUrlSearchParamsToString(params, PrCharset_Utf8)));
}

// ---------------------------------------------------------------------------------------------------------------------
// URL (url/#url-class)

PrUrl* urlOf(void* handle) {
    return static_cast<PrUrl*>(handle);
}

constexpr PrJsHostClass kUrlClass = {
    .name = "URL",
    .releaseFn = [](void* handle) { prUrlDestroy(urlOf(handle)); },
};

PrUrl* PR_NULLABLE thisUrl(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kUrlClass);
    return handle != nullptr ? urlOf(handle) : nullptr;
}

// url/#api-url-parser: the URL that the first argument names, resolved against the second if it is given, which is
// parsed first. Returns false for arguments that do not convert. `*out` is null if either does not parse.
bool parseArguments(PrJsCall* call, PrUrl* PR_NULLABLE* out) {
    PrJsRealm* realm = prJsCallRealm(call);
    *out = nullptr;
    PrStringView input = {};
    PrStringView base = {};
    bool hasBase = !prJsValueIsUndefined(prJsCallArg(call, 1));
    if (!webIdlJsToUsvString(realm, prJsCallArg(call, 0), &input) ||
            (hasBase && !webIdlJsToUsvString(realm, prJsCallArg(call, 1), &base)))
        return false;
    PrUrl* parsedBase = nullptr;
    if (!hasBase || prUrlCreate(base, nullptr, PrCharset_Utf8, &parsedBase) == PrStatus_Ok)
        prUrlCreate(input, parsedBase, PrCharset_Utf8, out);
    prUrlDestroy(parsedBase);
    return true;
}

// url/#dom-url-url
bool urlConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "URL must be called with new");
    PrUrl* url = nullptr;
    if (!parseArguments(call, &url))
        return false;
    if (url == nullptr)
        return typeError(realm, "Invalid URL");
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm, &kUrlClass, url)));
}

// url/#dom-url-parse and url/#dom-url-canparse, by `Can`.
template <bool Can>
bool urlParse(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrUrl* url = nullptr;
    if (!parseArguments(call, &url))
        return false;
    if (Can) {
        prUrlDestroy(url);
        return prJsCallReturn(call, prJsBool(url != nullptr));
    }
    if (url == nullptr)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(prJsCallRealm(call), &kUrlClass, url)));
}

// The getter and the setter of the component `Component` (url/#url-class). href's setter throws a TypeError for a URL
// that does not parse.
template <PrUrlComponent Component>
bool componentGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrUrl* url = thisUrl(call);
    return url != nullptr && prJsCallReturn(call, takeText(prJsCallRealm(call), prUrlComponent(url, Component)));
}

template <PrUrlComponent Component>
bool componentSet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrUrl* url = thisUrl(call);
    PrStringView value = {};
    if (url == nullptr || !webIdlJsToUsvString(realm, prJsCallArg(call, 0), &value))
        return false;
    return prUrlSetComponent(url, Component, value) == PrStatus_Ok || typeError(realm, "Invalid URL");
}

// url/#dom-url-searchparams: the URL's list, the same object each time.
bool urlSearchParams(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrUrl* url = thisUrl(call);
    if (url == nullptr)
        return false;
    PrJsObject* wrapper = prJsCallThisWrapper(call);
    return prJsCallReturn(call, jsSameObject(wrapper, kInternalSearchParams,
        [&](PrJsRealm* home) { return prJsObjectValue(prJsWrap(home, &kUrlParamsClass, prUrlSearchParams(url))); }));
}

template <PrUrlComponent Component>
constexpr PrJsMember component(PrStringView name) {
    return jsAttribute(name, componentGet<Component>, componentSet<Component>);
}

constexpr PrJsMember kUrlMembers[] = {
    jsStaticOperation("parse", 1, urlParse<false>),
    jsStaticOperation("canParse", 1, urlParse<true>),
    component<PrUrlComponent_Href>("href"),
    jsAttribute("origin", componentGet<PrUrlComponent_Origin>),
    component<PrUrlComponent_Protocol>("protocol"),
    component<PrUrlComponent_Username>("username"),
    component<PrUrlComponent_Password>("password"),
    component<PrUrlComponent_Host>("host"),
    component<PrUrlComponent_Hostname>("hostname"),
    component<PrUrlComponent_Port>("port"),
    component<PrUrlComponent_Pathname>("pathname"),
    component<PrUrlComponent_Search>("search"),
    jsAttribute("searchParams", urlSearchParams),
    component<PrUrlComponent_Hash>("hash"),
    jsOperation("toJSON", 0, componentGet<PrUrlComponent_Href>),
    jsOperation("toString", 0, componentGet<PrUrlComponent_Href>),
};

constexpr PrJsMember kParamsMembers[] = {
    jsAttribute("size", paramsSize),
    jsOperation("append", 2, paramsAppend),
    jsOperation("delete", 1, paramsDelete),
    jsOperation("get", 1, paramsGet),
    jsOperation("getAll", 1, paramsGetAll),
    jsOperation("has", 1, paramsHas),
    jsOperation("set", 2, paramsSet),
    jsOperation("sort", 0, paramsSort),
    jsOperation("toString", 0, paramsToString),
};

constexpr PrJsClassDesc kInterfaces[] = {
    {
        .name = "URL",
        .hostClass = &kUrlClass,
        .constructor = urlConstruct,
        .length = 1,
        .members = kUrlMembers,
        .memberCount = countOf(kUrlMembers),
    },
    {
        .name = "URLSearchParams",
        .hostClass = &kParamsClass,
        .constructor = paramsConstruct,
        .members = kParamsMembers,
        .memberCount = countOf(kParamsMembers),
        .flags = PrJsClassFlag_PairIterable,
    },
};

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prUrlJsBind(PrJsRealm* realm) {
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(realm, &interface, nullptr);
    // A URL's list is a URLSearchParams too.
    prJsRealmSetPrototype(realm, &kUrlParamsClass, prJsRealmClassPrototype(realm, "URLSearchParams"));
}

PrUrlSearchParams* PR_NULLABLE prUrlJsSearchParamsFromValue(PrJsValue value) {
    void* handle = prJsValueHandle(value, &kParamsClass);
    return handle != nullptr ? paramsOf(handle) : nullptr;
}

PR_ASSUME_NONNULL_END
