// A window's module scripts in lib/js (html_modules_js.h).
//
// html - https://html.spec.whatwg.org/multipage/

#include "html/js/src/html_modules_js.h"

#include "pr/alloc.h"
#include "pr/js_module.h"
#include "pr/memory.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/url.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

constexpr uint32_t kNoError = 0xFFFFFFFFu;

HtmlJsModules* modulesOf(HtmlJsRealm* realm) {
    return realm->modules;
}

// Resolves a module specifier against `base` (html/#resolve-a-module-specifier), and writes the URL, serialized. A
// specifier that is not a URL resolves against the base if it starts with "/", "./" or "../". Returns false for any
// other, which an import map would have to name.
bool resolveSpecifier(PrStringView specifier, PrStringView base, PrRawString* out) {
    PrUrl* parsed = nullptr;
    PrStatus status = PrStatus_InvalidData;
    if (prStringStartsWith(specifier, "/") || prStringStartsWith(specifier, "./") || prStringStartsWith(specifier, "../")) {
        PrUrl* baseUrl = nullptr;
        status = prUrlCreate(base, nullptr, PrCharset_Utf8, &baseUrl);
        if (status == PrStatus_Ok)
            status = prUrlCreate(specifier, baseUrl, PrCharset_Utf8, &parsed);
        prUrlDestroy(baseUrl);
    } else {
        status = prUrlCreate(specifier, nullptr, PrCharset_Utf8, &parsed);
    }
    if (status == PrStatus_Ok)
        *out = prUrlSerialize(parsed, PrUrlSerialization_Whole);
    prUrlDestroy(parsed);
    return status == PrStatus_Ok;
}

// The module type that an import's type attribute names (html/#module-type-from-module-request): JavaScript without
// one, which the null view is, or JSON. Returns false for any other, "javascript" and the empty type among them.
bool typeOf(PrStringView type, PrHtmlModuleType* out) {
    *out = type == "json" ? PrHtmlModuleType_Json : PrHtmlModuleType_JavaScript;
    return type.data == nullptr || type == "json";
}

// The host's number of the module of a name and a type, which it records if the map lacks it.
uint32_t recordModule(HtmlJsModules* modules, PrStringView name, PrHtmlModuleType type) {
    for (uint32_t i = 0; i < modules->modules.count; ++i) {
        const HtmlJsModule& module = modules->modules.data[i];
        if (prRawStringView(&module.name) == name && module.type == type)
            return i;
    }
    modules->modules.push({
        .name = prRawStringCopy(name),
        .base = prRawStringCopy(name),
        .type = type,
        .module = kPrJsNoModule,
        .error = kNoError,
        .parsed = false,
        .requests = {},
    });
    return modules->modules.count - 1;
}

// The host's number of the realm's module, or kJsNone.
uint32_t hostModuleOf(HtmlJsModules* modules, uint32_t module) {
    for (uint32_t i = 0; i < modules->modules.count; ++i) {
        if (modules->modules.data[i].module == module)
            return i;
    }
    return kNoError;
}

// The window's table of the errors that its modules keep.
PrJsValue errorTable(HtmlJsRealm* realm) {
    return prJsWrapperInternal(prJsRealmGlobal(realm->realm), kHtmlJsWindowModuleErrors);
}

// Keeps the exception that is pending as the module's error.
void keepError(HtmlJsRealm* realm, uint32_t index) {
    PrJsValue error = prJsExceptionTake(prJsRealmHeap(realm->realm));
    prJsArrayPush(prJsValueObject(errorTable(realm)), error);
    HtmlJsModules* modules = modulesOf(realm);
    modules->modules.data[index].error = modules->errors++;
}

// The first parse error of the graph of a module (html/#concept-script-parse-error), or undefined if it has none. A
// module that the page never parsed failed to fetch, which is a TypeError.
PrJsValue firstParseError(HtmlJsRealm* realm, uint32_t index) {
    HtmlJsModules* modules = modulesOf(realm);
    RawArray<bool> reached{};
    reached.resize(modules->modules.count);
    for (uint32_t i = 0; i < reached.count; ++i)
        reached.data[i] = false;
    RawArray<uint32_t> pending{};
    pending.push(index);
    reached.data[index] = true;
    PrJsValue error = prJsUndefined();
    for (uint32_t next = 0; next < pending.count && prJsValueIsUndefined(error); ++next) {
        const HtmlJsModule& module = modules->modules.data[pending.data[next]];
        if (module.error != kNoError) {
            prJsValueIndex(realm->realm, errorTable(realm), module.error, &error);
            continue;
        }
        if (!module.parsed) {
            prJsThrowError(realm->realm, PrJsErrorKind_TypeError, "a module of the graph was not fetched");
            error = prJsExceptionTake(prJsRealmHeap(realm->realm));
            continue;
        }
        for (uint32_t i = 0; i < module.requests.count; ++i) {
            uint32_t imported = module.requests.data[i];
            if (!reached.data[imported]) {
                reached.data[imported] = true;
                pending.push(imported);
            }
        }
    }
    reached.reset();
    pending.reset();
    return error;
}

// The realm's modules' resolution, as linking asks: the module that the page parsed of the URL that the specifier names
// from the referrer's base URL.
uint32_t resolveModule(void* context, PrJsRealm* jsRealm, uint32_t referrer, PrStringView specifier, PrStringView type) {
    HtmlJsRealm* realm = static_cast<HtmlJsRealm*>(context);
    HtmlJsModules* modules = modulesOf(realm);
    uint32_t from = hostModuleOf(modules, referrer);
    PrHtmlModuleType moduleType = PrHtmlModuleType_JavaScript;
    PrRawString url = prRawStringNull();
    uint32_t found = kNoError;
    if (from != kNoError && typeOf(type, &moduleType) &&
            resolveSpecifier(specifier, prRawStringView(&modules->modules.data[from].base), &url)) {
        for (uint32_t i = 0; i < modules->modules.count && found == kNoError; ++i) {
            const HtmlJsModule& module = modules->modules.data[i];
            if (prRawStringView(&module.name) == prRawStringView(&url) && module.type == moduleType)
                found = i;
        }
    }
    prRawStringReset(&url);
    if (found == kNoError || modules->modules.data[found].module == kPrJsNoModule) {
        prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "the module was not fetched");
        return kPrJsNoModule;
    }
    return modules->modules.data[found].module;
}

// An import() that waits on the page's fetch of its module's graph. The page reports Lost to it when the window's
// document is replaced or the page destroyed, before the engine releases the realm (windowClosed), so that the realm
// outlives every other outcome.
struct PendingImport {
    HtmlJsRealm* realm;
    uint32_t request;
    PrHtmlModuleType type;
    PrRawString url;
};

// Finishes an import() once the page has fetched its graph, or failed to. An import whose document is gone is dropped.
void imported(void* PR_NULLABLE context, PrStatus status) {
    PendingImport* pending = static_cast<PendingImport*>(context);
    if (status != PrStatus_Lost) {
        HtmlJsRealm* realm = pending->realm;
        PrJsHeap* heap = prJsRealmHeap(realm->realm);
        uint32_t scope = prJsScopeBegin(heap);
        uint32_t index = recordModule(modulesOf(realm), prRawStringView(&pending->url), pending->type);
        PrJsValue error = prJsUndefined();
        if (status != PrStatus_Ok) {
            prJsThrowError(realm->realm, PrJsErrorKind_TypeError, "the module failed to fetch");
            error = prJsExceptionTake(heap);
        } else {
            error = firstParseError(realm, index);
        }
        uint32_t module = prJsValueIsUndefined(error) ? modulesOf(realm)->modules.data[index].module : kPrJsNoModule;
        if (!prJsImportFinish(realm->realm, pending->request, module, error))
            htmlJsReport(realm->engine, realm->realm);
        prJsScopeEnd(heap, scope);
    }
    prRawStringReset(&pending->url);
    prMemoryFree(pending);
}

// Throws the TypeError of a specifier that does not resolve to a URL (html/#resolve-a-module-specifier), which names
// it.
bool throwUnresolved(PrJsRealm* realm, PrStringView specifier) {
    PrRawString message = prRawStringCopy("the module specifier '");
    prRawStringAppend(&message, specifier);
    prRawStringAppend(&message, "' does not resolve");
    prJsThrowError(realm, PrJsErrorKind_TypeError, prRawStringView(&message));
    prRawStringReset(&message);
    return false;
}

// import() (html/#hostloadimportedmodule): the page fetches the graph of the module that the specifier names from the
// referrer's base URL: a module's, or a classic script's, or the document's for code of another.
void importModule(void* context, PrJsRealm* jsRealm, uint32_t referrer, PrStringView referrerName,
        PrStringView specifier, PrStringView type, uint32_t request) {
    HtmlJsRealm* realm = static_cast<HtmlJsRealm*>(context);
    HtmlJsModules* modules = modulesOf(realm);
    PrRawString documentBase = prRawStringNull();
    PrStringView base = referrerName;
    uint32_t from = referrer != kPrJsNoModule ? hostModuleOf(modules, referrer) : kNoError;
    if (from != kNoError)
        base = prRawStringView(&modules->modules.data[from].base);
    for (uint32_t i = 0; from == kNoError && i < modules->classicNames.count; ++i) {
        if (prRawStringView(&modules->classicNames.data[i]) == referrerName)
            base = prRawStringView(&modules->classicBases.data[i]);
    }
    if (from == kNoError && base.size == 0 && realm->page != nullptr) {
        PrHtmlWindow* window = prHtmlPageWindow(realm->page);
        documentBase = prDomNodeBaseUri(prDomDocumentAsNode(prHtmlWindowDocument(window)));
        base = prRawStringView(&documentBase);
    }
    PrHtmlModuleType moduleType = PrHtmlModuleType_JavaScript;
    PrRawString url = prRawStringNull();
    bool typed = typeOf(type, &moduleType);
    bool resolved = typed && resolveSpecifier(specifier, base, &url);
    prRawStringReset(&documentBase);
    // A window whose scripting is disabled, as a frame's that a sandbox without allow-scripts holds, runs no module,
    // though script of another window runs in its realm.
    bool scripting = realm->page != nullptr && !prHtmlWindowScriptingDisabled(prHtmlPageWindow(realm->page));
    if (!resolved || !scripting) {
        prRawStringReset(&url);
        if (!typed)
            prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "the import's module type is not supported");
        else if (!resolved)
            throwUnresolved(jsRealm, specifier);
        else if (realm->page == nullptr)
            prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "the window has no browsing context to fetch the module");
        else
            prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "scripting is disabled in the module's window");
        prJsImportFinish(jsRealm, request, kPrJsNoModule, prJsExceptionTake(prJsRealmHeap(jsRealm)));
        return;
    }
    PendingImport* pending = allocZeroed<PendingImport>();
    *pending = {.realm = realm, .request = request, .type = moduleType, .url = url};
    prHtmlPageImportModule(realm->page, prRawStringView(&url), moduleType, imported, pending);
}

// import.meta.resolve(specifier) (html/#import-meta-resolve): the URL that the specifier names from the module's base
// URL, which the function holds.
bool metaResolve(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrStringView specifier = {};
    PrStringView base = {};
    if (!prJsValueToString(realm, prJsCallArg(call, 0), &specifier) || !prJsValueToString(realm, prJsCallHeld(call), &base))
        return false;
    PrRawString url = prRawStringNull();
    if (!resolveSpecifier(specifier, base, &url))
        return throwUnresolved(realm, specifier);
    prJsCallReturn(call, prJsString(prJsRealmHeap(realm), prRawStringView(&url)));
    prRawStringReset(&url);
    return true;
}

// import.meta's url and resolve (html/#hostgetimportmetaproperties).
void moduleMeta(void* context, PrJsRealm* jsRealm, uint32_t module, PrJsObject* meta) {
    HtmlJsRealm* realm = static_cast<HtmlJsRealm*>(context);
    HtmlJsModules* modules = modulesOf(realm);
    uint32_t index = hostModuleOf(modules, module);
    if (index == kNoError)
        return;
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    PrJsValue base = prJsString(heap, prRawStringView(&modules->modules.data[index].base));
    prJsObjectDefine(heap, meta, "url", base, PrJsAttribute_All);
    PrJsObject* resolve = prJsObjectCreateFunctionHolding(jsRealm, "resolve", 1, metaResolve, nullptr, base);
    prJsObjectDefine(heap, meta, "resolve", prJsObjectValue(resolve), PrJsAttribute_All);
}

// Reports what a module script's evaluation rejects with (html/#run-a-module-script).
bool evaluationRejected(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = static_cast<HtmlJsRealm*>(context);
    --modulesOf(realm)->evaluating;
    prJsThrow(prJsRealmHeap(realm->realm), prJsCallArg(call, 0));
    htmlJsReport(realm->engine, realm->realm);
    return true;
}

bool evaluationFulfilled(void* PR_NULLABLE context, PrJsCall*) {
    --modulesOf(static_cast<HtmlJsRealm*>(context))->evaluating;
    return true;
}

} // namespace

void htmlJsDefineModules(HtmlJsRealm* realm) {
    realm->modules = allocZeroed<HtmlJsModules>();
    prJsWrapperSetInternal(prJsRealmGlobal(realm->realm), kHtmlJsWindowModuleErrors,
        prJsObjectValue(prJsObjectCreateArray(realm->realm)));
    const PrJsModuleHost host = {
        .context = realm,
        .resolve = resolveModule,
        .import = importModule,
        .meta = moduleMeta,
    };
    prJsRealmSetModuleHost(realm->realm, &host);
}

void htmlJsModulesReset(HtmlJsRealm* realm) {
    HtmlJsModules* modules = realm->modules;
    if (modules == nullptr)
        return;
    for (uint32_t i = 0; i < modules->modules.count; ++i) {
        prRawStringReset(&modules->modules.data[i].name);
        prRawStringReset(&modules->modules.data[i].base);
        modules->modules.data[i].requests.reset();
    }
    modules->modules.reset();
    for (uint32_t i = 0; i < modules->classicNames.count; ++i) {
        prRawStringReset(&modules->classicNames.data[i]);
        prRawStringReset(&modules->classicBases.data[i]);
    }
    modules->classicNames.reset();
    modules->classicBases.reset();
    prMemoryFree(modules);
    realm->modules = nullptr;
}

uint32_t htmlJsParseModule(HtmlJsRealm* realm, const PrHtmlScript* script, PrHtmlModuleRequestFn request,
        void* PR_NULLABLE requestContext) {
    HtmlJsModules* modules = modulesOf(realm);
    PrJsHeap* heap = prJsRealmHeap(realm->realm);
    uint32_t scope = prJsScopeBegin(heap);
    // An inline module script is a module of its own, which no import names.
    PrTextBuffer name = {};
    if (!script->external) {
        prTextBufferAppend(&name, "[inline ");
        prTextBufferAppendU64(&name, ++modules->inlineModules, 10);
        prTextBufferAppend(&name, "] ");
    }
    prTextBufferAppend(&name, script->url);
    uint32_t index = recordModule(modules, prTextBufferView(&name), script->moduleType);
    if (!modules->modules.data[index].parsed) {
        HtmlJsModule* module = &modules->modules.data[index];
        module->parsed = true;
        prRawStringReplace(&module->base, script->baseUrl);
        if (script->moduleType == PrHtmlModuleType_Json) {
            PrJsValue value = prJsUndefined();
            if (prJsJsonParse(realm->realm, script->source, &value)) {
                module->module = prJsModuleCreateDefault(realm->realm, prTextBufferView(&name), value);
            } else {
                // The SyntaxError was made in the module's text (html/#extract-error).
                PrJsValue error = prJsExceptionTake(heap);
                prJsErrorSetLocation(realm->realm, error, script->url, 1);
                prJsThrow(heap, error);
                keepError(realm, index);
            }
        } else {
            uint32_t firstLine = script->line != 0 ? script->line : 1;
            uint32_t parsed = prJsModuleParse(realm->realm, script->source, prTextBufferView(&name), firstLine);
            modules->modules.data[index].module = parsed;
            if (parsed == kPrJsNoModule)
                keepError(realm, index);
        }
        // Each import resolves against the module's base URL, and names a type that the host supports
        // (html/#creating-a-javascript-module-script).
        uint32_t parsed = modules->modules.data[index].module;
        uint32_t count = 0;
        if (parsed != kPrJsNoModule && script->moduleType == PrHtmlModuleType_JavaScript)
            count = prJsModuleRequestCount(realm->realm, parsed);
        for (uint32_t i = 0; i < count; ++i) {
            PrStringView specifier = prJsModuleRequestSpecifier(realm->realm, parsed, i);
            PrHtmlModuleType type = PrHtmlModuleType_JavaScript;
            PrRawString url = prRawStringNull();
            bool typed = typeOf(prJsModuleRequestType(realm->realm, parsed, i), &type);
            if (!typed || !resolveSpecifier(specifier, script->baseUrl, &url)) {
                if (!typed)
                    prJsThrowError(realm->realm, PrJsErrorKind_TypeError, "the import's module type is not supported");
                else
                    throwUnresolved(realm->realm, specifier);
                keepError(realm, index);
                modules->modules.data[index].requests.reset();
                prRawStringReset(&url);
                break;
            }
            uint32_t imported = recordModule(modules, prRawStringView(&url), type);
            modules->modules.data[index].requests.push(imported);
            prRawStringReset(&url);
        }
    }
    prTextBufferReset(&name);
    for (uint32_t i = 0; i < modules->modules.data[index].requests.count; ++i) {
        const HtmlJsModule& imported = modules->modules.data[modules->modules.data[index].requests.data[i]];
        request(requestContext, prRawStringView(&imported.name), imported.type);
    }
    prJsScopeEnd(heap, scope);
    return index;
}

void htmlJsRunModule(HtmlJsRealm* realm, uint32_t module) {
    PrJsHeap* heap = prJsRealmHeap(realm->realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue error = firstParseError(realm, module);
    uint32_t number = modulesOf(realm)->modules.data[module].module;
    if (!prJsValueIsUndefined(error)) {
        prJsThrow(heap, error);
        htmlJsReport(realm->engine, realm->realm);
    } else if (!prJsModuleLink(realm->realm, number)) {
        htmlJsReport(realm->engine, realm->realm);
    } else {
        PrJsObject* evaluation = prJsModuleEvaluate(realm->realm, number);
        if (evaluation == nullptr) {
            // Script terminated, which the report says, and the module's evaluation never ends.
            htmlJsReport(realm->engine, realm->realm);
        } else {
            PrJsObject* onFulfilled = prJsObjectCreateFunction(realm->realm, "", 1, evaluationFulfilled, realm);
            PrJsObject* onRejected = prJsObjectCreateFunction(realm->realm, "", 1, evaluationRejected, realm);
            prJsPromiseThen(realm->realm, evaluation, prJsObjectValue(onFulfilled), prJsObjectValue(onRejected));
            ++modulesOf(realm)->evaluating;
        }
    }
    prJsScopeEnd(heap, scope);
}

uint32_t htmlJsModulesEvaluating(const HtmlJsRealm* realm) {
    return realm->modules != nullptr ? realm->modules->evaluating : 0;
}

void htmlJsRecordClassicScript(HtmlJsRealm* realm, PrStringView name, PrStringView base) {
    HtmlJsModules* modules = modulesOf(realm);
    for (uint32_t i = 0; i < modules->classicNames.count; ++i) {
        if (prRawStringView(&modules->classicNames.data[i]) == name) {
            prRawStringReplace(&modules->classicBases.data[i], base);
            return;
        }
    }
    modules->classicNames.push(prRawStringCopy(name));
    modules->classicBases.push(prRawStringCopy(base));
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
