// Modules (js_module.h). A module is an object of JsObjectClass_Module, which owns its record. Its body's code is a
// generator's: linking calls it, which makes the module's environment and suspends, and evaluating resumes the state
// that the call returned. A module that awaits settles the promise in its state's `primitive` as an async function
// does, whose reactions continue the graph's evaluation.
//
// ecma262 - https://tc39.es/ecma262/#sec-modules

#include "js/src/js_module.h"

#include "pr/alloc.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/memory.h"
#include "pr/sort.h"

#include "js/src/js_api.h"
#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_parser.h"
#include "js/src/js_promise.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// The states of a cyclic module record (ecma262/#sec-cyclic-module-records).
enum {
    ModuleStatus_Unlinked,
    ModuleStatus_Linking,
    ModuleStatus_Linked,
    ModuleStatus_Evaluating,
    ModuleStatus_EvaluatingAsync,
    ModuleStatus_Evaluated,
};
typedef uint8_t ModuleStatus;

// [[AsyncEvaluationOrder]]: unset, or done, or the order in which a module began to evaluate asynchronously.
constexpr uint64_t kOrderUnset = 0;
constexpr uint64_t kOrderDone = ~uint64_t(0);

// A module that the module imports: its specifier and type, and the module that it resolved to, once it has.
struct Request {
    JsString* specifier;
    JsString* PR_NULLABLE type;
    JsObject* PR_NULLABLE module;
};

// What a name resolves to (ecma262/#resolvedbinding-record): a slot of a module's environment, or with kJsNone, the
// module's namespace.
struct Resolution {
    enum { None, Ambiguous, Binding, Thrown } kind;    // Thrown: the search nested past the native stack
    JsObject* PR_NULLABLE module;
    uint32_t slot;
};

// A module's record. A module of a default value (prJsModuleCreateDefault) has no function, and its one export is its
// value, at slot 0.
struct Record {
    JsString* name;
    RawArray<Request> requests;
    JsModuleInfo info;
    RawArray<Resolution> imports;           // by import entry, once linked
    JsFunctionObject* PR_NULLABLE function;
    JsInternalObject* PR_NULLABLE state;     // the body, suspended until it evaluates
    JsEnvironment* PR_NULLABLE environment;
    JsObject* PR_NULLABLE ns;
    JsObject* PR_NULLABLE meta;
    JsInternalObject* PR_NULLABLE promise;   // [[TopLevelCapability]]
    JsObject* PR_NULLABLE cycleRoot;
    RawArray<JsObject*> asyncParents;
    RawArray<uint32_t> namespaceNames;      // the names of the namespace's exports, in the order of their code units
    RawArray<JsKey> namespaceKeys;          // by namespace name
    JsHashTable namespaceIndex;             // a namespace key (jsKeyTableKey) to its index in namespaceKeys
    RawArray<Resolution> namespaceBindings; // by namespace name
    PrJsValue error;                        // [[EvaluationError]], if hasError
    PrJsValue value;                        // a default module's value
    uint64_t asyncOrder;
    uint32_t number;
    uint32_t dfsIndex;
    uint32_t dfsAncestorIndex;
    uint32_t pendingAsyncDependencies;
    ModuleStatus status;
    bool hasError;
    bool hasTla;
    bool gathered;                          // listed by the GatherAvailableAncestors that runs
};

Record* recordOf(const JsObject* module) {
    return static_cast<Record*>(jsAs<JsInternalObject>(module)->nativeContext);
}

// The record of a module whose references the caller is about to change, past the write barrier.
Record* changing(JsObject* module) {
    jsWriteBarrier(module);
    return recordOf(module);
}

bool cyclic(const JsObject* module) {
    return recordOf(module)->function != nullptr;
}

bool rejectPending(JsRealm* realm, JsInternalObject* promise) {
    if (realm->heap->terminating)
        return false;
    jsPromiseReject(realm, promise, jsExceptionTake(realm->heap));
    return true;
}

// Throws an error whose message is a name's text and then `suffix`.
bool throwNamed(JsRealm* realm, PrJsErrorKind kind, uint32_t name, PrStringView suffix) {
    PrRawString text = prRawStringCopy(jsStringView(jsNameString(realm->heap, name)));
    prRawStringAppend(&text, suffix);
    bool ok = jsThrow(realm, kind, prRawStringView(&text));
    prRawStringReset(&text);
    return ok;
}

JsObject* createModule(JsRealm* realm, JsString* name) {
    JsHeap* heap = realm->heap;
    if (realm->modules == nullptr)
        realm->modules = jsArrayCreate(heap, realm, 0);
    JsInternalObject* module = jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_Module);
    Record* record = allocZeroed<Record>();
    record->name = name;
    record->error = kJsUndefined;
    record->value = kJsUndefined;
    record->number = jsAs<JsArrayObject>(realm->modules)->length;
    module->nativeContext = record;
    jsArrayPush(realm->modules, jsCellValue(module));
    return module;
}

PrStringView viewOf(const JsString* PR_NULLABLE string) {
    return string != nullptr ? jsStringView(string) : PrStringView{""};
}

// The type that a request's import attributes give, or the null view if they give none, which an empty type is not.
PrStringView typeOf(const JsString* PR_NULLABLE type) {
    if (type == nullptr)
        return {};
    PrStringView view = jsStringView(type);
    return view.data != nullptr ? view : PrStringView{""};
}

// GetImportedModule (ecma262/#sec-GetImportedModule): the module of the request, which the host resolves the first
// time.
JsObject* PR_NULLABLE importedModule(JsRealm* realm, JsObject* module, uint32_t index) {
    Record* record = recordOf(module);
    if (JsObject* resolved = record->requests.data[index].module)
        return resolved;
    const PrJsModuleHost& host = realm->moduleHost;
    if (host.resolve == nullptr) {
        jsThrow(realm, PrJsErrorKind_TypeError, "the realm cannot import modules");
        return nullptr;
    }
    const Request& request = record->requests.data[index];
    uint32_t number = host.resolve(host.context, static_cast<PrJsRealm*>(realm), record->number,
        viewOf(request.specifier), typeOf(request.type));
    JsObject* resolved = number != kPrJsNoModule ? jsModuleOf(realm, number) : nullptr;
    if (resolved == nullptr) {
        if (!realm->heap->hasException)
            jsThrow(realm, PrJsErrorKind_TypeError, "the host resolved no module");
        return nullptr;
    }
    changing(module)->requests.data[index].module = resolved;
    return resolved;
}

// ResolveExport (ecma262/#sec-resolveexport): what the module's export `name` resolves to, through its indirect and
// star exports. Every module that the search reaches has resolved its requests.
struct ResolveStep {
    JsObject* module;
    uint32_t name;
};

// The steps that a ResolveExport has taken (its resolveSet), with an index of them, so that a step is found at once
// however many there are, as a module that star exports many others takes.
struct ResolveSet {
    RawArray<ResolveStep> steps;
    HashIndex index;

    // Adds the step, or returns false if the set has it.
    bool add(JsObject* module, uint32_t name) {
        uint32_t hash = prHashPointer(module, name);
        auto same = [&](uint32_t at) { return steps.data[at].module == module && steps.data[at].name == name; };
        if (index.find(hash, same) != kHashMissing)
            return false;
        index.insert(hash, steps.count);
        steps.push({module, name});
        return true;
    }

    void reset() {
        steps.reset();
        index.reset();
    }
};

Resolution resolveExport(JsRealm* realm, JsObject* module, uint32_t name, ResolveSet* visited);

// ResolveExport of a module that another's export reaches, a level of the search's recursion (jsStackLevel).
Resolution resolveLevel(JsRealm* realm, JsObject* module, uint32_t name, ResolveSet* visited) {
    Resolution resolution = {Resolution::Thrown, nullptr, 0};
    jsStackLevel(realm, [&] {
        resolution = resolveExport(realm, module, name, visited);
        return true;
    });
    return resolution;
}

Resolution resolveExport(JsRealm* realm, JsObject* module, uint32_t name, ResolveSet* visited) {
    const Record* record = recordOf(module);
    if (!cyclic(module)) {
        if (name == jsNameFromText(realm->heap, "default"))
            return {Resolution::Binding, module, 0};
        return {Resolution::None, nullptr, 0};
    }
    if (!visited->add(module, name))
        return {Resolution::None, nullptr, 0};  // a circular import request
    for (uint32_t i = 0; i < record->info.localExports.count; ++i) {
        const JsModuleExportEntry& entry = record->info.localExports.data[i];
        if (entry.name == name)
            return {Resolution::Binding, module, entry.slot};
    }
    for (uint32_t i = 0; i < record->info.indirectExports.count; ++i) {
        const JsModuleExportEntry& entry = record->info.indirectExports.data[i];
        if (entry.name != name)
            continue;
        JsObject* imported = record->requests.data[entry.request].module;
        if (entry.importName == kJsNone)
            return {Resolution::Binding, imported, kJsNone};
        return resolveLevel(realm, imported, entry.importName, visited);
    }
    // A star export never exports default.
    if (name == jsNameFromText(realm->heap, "default"))
        return {Resolution::None, nullptr, 0};
    Resolution star = {Resolution::None, nullptr, 0};
    for (uint32_t i = 0; i < record->info.starExports.count; ++i) {
        JsObject* imported = record->requests.data[record->info.starExports.data[i].request].module;
        Resolution resolution = resolveLevel(realm, imported, name, visited);
        if (resolution.kind == Resolution::Ambiguous || resolution.kind == Resolution::Thrown)
            return resolution;
        if (resolution.kind == Resolution::None)
            continue;
        if (star.kind == Resolution::None)
            star = resolution;
        else if (resolution.module != star.module || resolution.slot != star.slot)
            return {Resolution::Ambiguous, nullptr, 0};
    }
    return star;
}

Resolution resolve(JsRealm* realm, JsObject* module, uint32_t name) {
    ResolveSet visited{};
    Resolution resolution = resolveExport(realm, module, name, &visited);
    visited.reset();
    return resolution;
}

// GetExportedNames (ecma262/#sec-getexportednames). Returns false after throwing, as a chain of star exports that nests
// past the native stack does.
bool exportedNames(JsRealm* realm, JsObject* module, JsHashTable* visited, RawArray<uint32_t>* out) {
    const Record* record = recordOf(module);
    if (!cyclic(module)) {
        out->push(jsNameFromText(realm->heap, "default"));
        return true;
    }
    // The modules of the exportStarSet, by their addresses, so that a module is found at once.
    uint32_t* inSet = visited->findOrInsert(uintptr_t(module), 0);
    if (*inSet != 0)
        return true;
    *inSet = 1;
    for (uint32_t i = 0; i < record->info.localExports.count; ++i)
        out->push(record->info.localExports.data[i].name);
    for (uint32_t i = 0; i < record->info.indirectExports.count; ++i)
        out->push(record->info.indirectExports.data[i].name);
    uint32_t nameDefault = jsNameFromText(realm->heap, "default");
    // The names that `out` holds, so that a star export adds each once.
    JsHashTable known{};
    for (uint32_t name : *out)
        known.findOrInsert(uintptr_t(name) + 1, 0);
    for (uint32_t i = 0; i < record->info.starExports.count; ++i) {
        RawArray<uint32_t> names{};
        JsObject* starred = record->requests.data[record->info.starExports.data[i].request].module;
        if (!jsStackLevel(realm, [&] { return exportedNames(realm, starred, visited, &names); })) {
            names.reset();
            known.reset();
            return false;
        }
        for (uint32_t n = 0; n < names.count; ++n) {
            if (names.data[n] == nameDefault)
                continue;
            uint32_t* seen = known.findOrInsert(uintptr_t(names.data[n]) + 1, 0);
            if (*seen != 0)
                continue;
            *seen = 1;
            out->push(names.data[n]);
        }
        names.reset();
    }
    known.reset();
    return true;
}

// GetModuleNamespace (ecma262/#sec-getmodulenamespace): the namespace of the names that resolve to one binding, in the
// order of their code units, or null after throwing, as a search of the exports that nests past the native stack does.
JsObject* PR_NULLABLE moduleNamespace(JsRealm* realm, JsObject* module) {
    if (JsObject* ns = recordOf(module)->ns)
        return ns;
    JsHeap* heap = realm->heap;
    JsHashTable visited{};
    RawArray<uint32_t> names{};
    bool ok = exportedNames(realm, module, &visited, &names);
    visited.reset();
    if (!ok) {
        names.reset();
        return nullptr;
    }
    // The names resolve first, so that a search that throws leaves the module without a part of a namespace.
    RawArray<Resolution> resolutions{};
    for (uint32_t i = 0; i < names.count && ok; ++i) {
        resolutions.push(resolve(realm, module, names.data[i]));
        ok = resolutions.last().kind != Resolution::Thrown;
    }
    if (!ok) {
        names.reset();
        resolutions.reset();
        return nullptr;
    }
    // The names that resolve to one binding, by their code units, each beside its binding.
    struct Export {
        uint32_t name;
        Resolution resolution;
    };
    RawArray<Export> exports{};
    for (uint32_t i = 0; i < names.count; ++i) {
        if (resolutions.data[i].kind == Resolution::Binding)
            exports.push({names.data[i], resolutions.data[i]});
    }
    stableSortItems(Span<Export>(exports.data, exports.count), [heap](const Export& a, const Export& b) {
        return jsStringCompare(jsNameString(heap, a.name), jsNameString(heap, b.name)) < 0;
    });
    Record* record = changing(module);
    for (const Export& entry : exports) {
        record->namespaceNames.push(entry.name);
        record->namespaceKeys.push(jsKeyOf(heap, jsNameString(heap, entry.name)));
        record->namespaceBindings.push(entry.resolution);
    }
    exports.reset();
    names.reset();
    resolutions.reset();
    for (uint32_t i = 0; i < record->namespaceKeys.count; ++i)
        *record->namespaceIndex.findOrInsert(jsKeyTableKey(record->namespaceKeys.data[i]), i) = i;
    JsInternalObject* ns = jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_Proxy);
    ns->home = module;
    ns->extensible = false;
    record->ns = ns;
    return ns;
}

// The value of a binding that a name resolved to, which throws a ReferenceError for `name` in its temporal dead zone.
bool bindingValue(JsRealm* realm, const Resolution& resolution, uint32_t name, PrJsValue* out) {
    if (resolution.slot == kJsNone) {
        JsObject* ns = moduleNamespace(realm, resolution.module);
        if (ns == nullptr)
            return false;
        *out = jsCellValue(ns);
        return true;
    }
    const Record* target = recordOf(resolution.module);
    if (!cyclic(resolution.module)) {
        *out = target->value;
        return true;
    }
    *out = target->environment != nullptr ? target->environment->variables.data[resolution.slot] : kJsHole;
    if (jsIsHole(*out))
        return throwNamed(realm, PrJsErrorKind_ReferenceError, name, " is not initialized");
    return true;
}

// InitializeEnvironment (ecma262/#sec-source-text-module-record-initialize-environment): resolves the indirect exports
// and the imports, and runs the body up to where it suspends, which makes its environment and its functions.
bool initializeEnvironment(JsRealm* realm, JsObject* module) {
    Record* record = recordOf(module);
    for (uint32_t i = 0; i < record->info.indirectExports.count; ++i) {
        uint32_t name = record->info.indirectExports.data[i].name;
        Resolution resolution = resolve(realm, module, name);
        if (resolution.kind == Resolution::Thrown)
            return false;
        if (resolution.kind != Resolution::Binding)
            return throwNamed(realm, PrJsErrorKind_SyntaxError, name, " is exported but resolves to no one binding");
    }
    for (uint32_t i = 0; i < record->info.imports.count; ++i) {
        const JsModuleImportEntry& entry = record->info.imports.data[i];
        JsObject* imported = record->requests.data[entry.request].module;
        Resolution resolution = {Resolution::Binding, imported, kJsNone};
        if (entry.name != kJsNone)
            resolution = resolve(realm, imported, entry.name);
        if (resolution.kind == Resolution::Thrown)
            return false;
        if (resolution.kind != Resolution::Binding)
            return throwNamed(realm, PrJsErrorKind_SyntaxError, entry.name, " is imported but resolves to no one binding");
        if (resolution.slot == kJsNone && moduleNamespace(realm, resolution.module) == nullptr)
            return false;
        changing(module)->imports.data[i] = resolution;
    }
    PrJsValue state = kJsUndefined;
    if (!jsCall(realm, jsCellValue(record->function), kJsUndefined, nullptr, 0, &state))
        return false;
    JsInternalObject* body = jsAs<JsInternalObject>(jsObjectOf(state));
    jsWriteBarrier(body);
    body->home = module;
    record = changing(module);
    record->state = body;
    record->environment = body->environment;
    return true;
}

// InnerModuleLinking (ecma262/#sec-InnerModuleLinking).
bool innerLink(JsRealm* realm, JsObject* module, RawArray<JsObject*>* stack, uint32_t* index) {
    Record* record = recordOf(module);
    if (!cyclic(module) || record->status != ModuleStatus_Unlinked)
        return true;
    record->status = ModuleStatus_Linking;
    record->dfsIndex = *index;
    record->dfsAncestorIndex = *index;
    ++*index;
    stack->push(module);
    for (uint32_t i = 0; i < record->requests.count; ++i) {
        JsObject* required = record->requests.data[i].module;
        if (!jsStackLevel(realm, [&] { return innerLink(realm, required, stack, index); }))
            return false;
        const Record* requiredRecord = recordOf(required);
        if (cyclic(required) && requiredRecord->status == ModuleStatus_Linking && requiredRecord->dfsAncestorIndex <
                record->dfsAncestorIndex)
            record->dfsAncestorIndex = requiredRecord->dfsAncestorIndex;
    }
    if (!initializeEnvironment(realm, module))
        return false;
    if (record->dfsAncestorIndex == record->dfsIndex) {
        for (;;) {
            JsObject* done = stack->last();
            stack->pop();
            recordOf(done)->status = ModuleStatus_Linked;
            if (done == module)
                break;
        }
    }
    return true;
}

// LoadRequestedModules (ecma262/#sec-LoadRequestedModules): resolves the requests of every module that the graph
// reaches, so that resolving an export finds each module that it passes.
bool loadGraph(JsRealm* realm, JsObject* root) {
    RawArray<JsObject*> pending{};
    JsHashTable visited{};
    pending.push(root);
    bool ok = true;
    while (ok && pending.count != 0) {
        JsObject* module = pending.last();
        pending.pop();
        if (!cyclic(module))
            continue;
        uint32_t* seen = visited.findOrInsert(uintptr_t(module), 0);
        if (*seen != 0)
            continue;
        *seen = 1;
        for (uint32_t i = 0; ok && i < recordOf(module)->requests.count; ++i) {
            JsObject* required = importedModule(realm, module, i);
            ok = required != nullptr;
            if (ok)
                pending.push(required);
        }
    }
    pending.reset();
    visited.reset();
    return ok;
}

bool link(JsRealm* realm, JsObject* module) {
    if (!loadGraph(realm, module))
        return false;
    RawArray<JsObject*> stack{};
    uint32_t index = 0;
    bool ok = innerLink(realm, module, &stack, &index);
    if (!ok) {
        // A graph that failed to link links again from the start.
        for (uint32_t i = 0; i < stack.count; ++i) {
            Record* record = changing(stack.data[i]);
            record->status = ModuleStatus_Unlinked;
            record->state = nullptr;
            record->environment = nullptr;
        }
    }
    stack.reset();
    return ok;
}

// ExecuteModule of a module that does not await: runs its body to its end.
bool executeModule(JsRealm* realm, JsObject* module) {
    PrJsValue result = kJsUndefined;
    bool suspended = false;
    bool awaiting = false;
    return jsFrameResume(realm, recordOf(module)->state, kJsUndefined, JsResume_Next, &result, &suspended, &awaiting);
}

void asyncFulfilled(JsRealm* realm, JsObject* module);
void asyncRejected(JsRealm* realm, JsObject* module, PrJsValue error);

// The reactions to the promise of a module's body that awaits, by the magic: 0 for its fulfillment, and 1 for its
// rejection. Each holds the module in its target.
bool bodySettled(JsCallInfo* call) {
    JsObject* module = call->callee->target;
    call->result = kJsUndefined;
    if (call->callee->magic == 0)
        asyncFulfilled(call->realm, module);
    else
        asyncRejected(call->realm, module, jsArg(call, 0));
    return !call->realm->heap->terminating;
}

// Runs the body of a module that awaits, with what it resumes with, until it awaits or ends. Its end settles the
// promise of its state, as an async function's settles its own.
bool runAsyncBody(JsRealm* realm, JsInternalObject* state, PrJsValue value, uint8_t mode) {
    PrJsValue result = kJsUndefined;
    bool suspended = false;
    bool awaiting = false;
    bool ok = jsFrameResume(realm, state, value, mode, &result, &suspended, &awaiting);
    if (realm->heap->terminating)
        return false;
    if (awaiting)
        return true;
    JsInternalObject* promise = jsAs<JsInternalObject>(jsObjectOf(state->primitive));
    if (ok)
        return jsPromiseResolve(realm, promise, kJsUndefined);
    return rejectPending(realm, promise);
}

// ExecuteAsyncModule (ecma262/#sec-execute-async-module).
bool executeAsyncModule(JsRealm* realm, JsObject* module) {
    JsInternalObject* state = recordOf(module)->state;
    JsInternalObject* promise = jsPromiseCreate(realm);
    jsWriteBarrier(state);
    state->primitive = jsCellValue(promise);
    JsNativeObject* onFulfilled = jsNativeCreate(realm, "", 1, bodySettled, 0);
    onFulfilled->target = module;
    JsNativeObject* onRejected = jsNativeCreate(realm, "", 1, bodySettled, 1);
    onRejected->target = module;
    jsPromiseThen(realm, promise, jsCellValue(onFulfilled), jsCellValue(onRejected));
    return runAsyncBody(realm, state, kJsUndefined, JsResume_Next);
}

// GatherAvailableAncestors (ecma262/#sec-gather-available-ancestors), with a stack of its own in place of the
// recursion, as a chain of async parents may be longer than the native stack holds. Each module that it lists is
// marked, so that it is listed once.
void gatherAncestors(JsObject* module, RawArray<JsObject*>* out) {
    RawArray<JsObject*> pending{};
    pending.push(module);
    while (pending.count != 0) {
        const Record* record = recordOf(pending.last());
        pending.pop();
        for (uint32_t i = 0; i < record->asyncParents.count; ++i) {
            JsObject* parent = record->asyncParents.data[i];
            Record* parentRecord = recordOf(parent);
            if (parentRecord->gathered || recordOf(parentRecord->cycleRoot)->hasError)
                continue;
            if (--parentRecord->pendingAsyncDependencies == 0) {
                parentRecord->gathered = true;
                out->push(parent);
                if (!parentRecord->hasTla)
                    pending.push(parent);
            }
        }
    }
    pending.reset();
    for (JsObject* listed : *out)
        recordOf(listed)->gathered = false;
}

void settleTop(JsRealm* realm, Record* record) {
    if (record->promise != nullptr && record->hasError)
        jsPromiseReject(realm, record->promise, record->error);
    else if (record->promise != nullptr)
        jsPromiseResolve(realm, record->promise, kJsUndefined);
}

// AsyncModuleExecutionFulfilled (ecma262/#sec-async-module-execution-fulfilled).
void asyncFulfilled(JsRealm* realm, JsObject* module) {
    Record* record = recordOf(module);
    if (record->status == ModuleStatus_Evaluated)
        return;
    record->asyncOrder = kOrderDone;
    record->status = ModuleStatus_Evaluated;
    settleTop(realm, record);
    RawArray<JsObject*> ready{};
    gatherAncestors(module, &ready);
    // In the order in which they began to evaluate asynchronously.
    stableSortItems(Span<JsObject*>(ready.data, ready.count),
        [](JsObject* a, JsObject* b) { return recordOf(a)->asyncOrder < recordOf(b)->asyncOrder; });
    for (uint32_t i = 0; i < ready.count && !realm->heap->terminating; ++i) {
        JsObject* parent = ready.data[i];
        Record* parentRecord = recordOf(parent);
        if (parentRecord->status == ModuleStatus_Evaluated)
            continue;
        if (parentRecord->hasTla) {
            executeAsyncModule(realm, parent);
        } else if (!executeModule(realm, parent)) {
            if (!realm->heap->terminating)
                asyncRejected(realm, parent, jsExceptionTake(realm->heap));
        } else {
            parentRecord->asyncOrder = kOrderDone;
            parentRecord->status = ModuleStatus_Evaluated;
            settleTop(realm, parentRecord);
        }
    }
    ready.reset();
}

// AsyncModuleExecutionRejected (ecma262/#sec-async-module-execution-rejected), with a stack of its own in place of the
// recursion, in the recursion's order: a module, then each of its parents in turn with theirs.
void asyncRejected(JsRealm* realm, JsObject* module, PrJsValue error) {
    RawArray<JsObject*> pending{};
    pending.push(module);
    while (pending.count != 0) {
        JsObject* next = pending.last();
        pending.pop();
        Record* record = changing(next);
        if (record->status == ModuleStatus_Evaluated)
            continue;
        record->error = error;
        record->hasError = true;
        record->status = ModuleStatus_Evaluated;
        record->asyncOrder = kOrderDone;
        // The module's own capability rejects before its parents' do.
        settleTop(realm, record);
        for (uint32_t i = record->asyncParents.count; i-- != 0;)
            pending.push(record->asyncParents.data[i]);
    }
    pending.reset();
}

// InnerModuleEvaluation (ecma262/#sec-innermoduleevaluation).
bool innerEvaluate(JsRealm* realm, JsObject* module, RawArray<JsObject*>* stack, uint32_t* index) {
    Record* record = recordOf(module);
    if (!cyclic(module))
        return true;
    if (record->status == ModuleStatus_EvaluatingAsync || record->status == ModuleStatus_Evaluated)
        return !record->hasError || jsThrowValue(realm->heap, record->error);
    if (record->status == ModuleStatus_Evaluating)
        return true;
    record->status = ModuleStatus_Evaluating;
    record->dfsIndex = *index;
    record->dfsAncestorIndex = *index;
    record->pendingAsyncDependencies = 0;
    ++*index;
    stack->push(module);
    for (uint32_t i = 0; i < record->requests.count; ++i) {
        JsObject* required = record->requests.data[i].module;
        if (!jsStackLevel(realm, [&] { return innerEvaluate(realm, required, stack, index); }))
            return false;
        if (!cyclic(required))
            continue;
        Record* requiredRecord = recordOf(required);
        if (requiredRecord->status == ModuleStatus_Evaluating) {
            if (requiredRecord->dfsAncestorIndex < record->dfsAncestorIndex)
                record->dfsAncestorIndex = requiredRecord->dfsAncestorIndex;
        } else {
            required = requiredRecord->cycleRoot;
            requiredRecord = recordOf(required);
            if (requiredRecord->hasError)
                return jsThrowValue(realm->heap, requiredRecord->error);
        }
        if (requiredRecord->asyncOrder != kOrderUnset && requiredRecord->asyncOrder != kOrderDone) {
            ++record->pendingAsyncDependencies;
            changing(required)->asyncParents.push(module);
        }
    }
    if (record->pendingAsyncDependencies > 0 || record->hasTla) {
        record->asyncOrder = ++realm->heap->moduleAsyncOrder;
        if (record->pendingAsyncDependencies == 0 && !executeAsyncModule(realm, module))
            return false;
    } else if (!executeModule(realm, module)) {
        return false;
    }
    if (record->dfsAncestorIndex == record->dfsIndex) {
        for (;;) {
            JsObject* done = stack->last();
            stack->pop();
            Record* doneRecord = changing(done);
            bool synchronous = doneRecord->asyncOrder == kOrderUnset;
            doneRecord->status = synchronous ? ModuleStatus_Evaluated : ModuleStatus_EvaluatingAsync;
            doneRecord->cycleRoot = module;
            if (done == module)
                break;
        }
    }
    return true;
}

// Evaluate (ecma262/#sec-moduleevaluation).
JsInternalObject* evaluate(JsRealm* realm, JsObject* module) {
    JsHeap* heap = realm->heap;
    Record* record = recordOf(module);
    if (!cyclic(module)) {
        if (record->promise == nullptr) {
            JsInternalObject* promise = jsPromiseCreate(realm);
            jsPromiseResolve(realm, promise, kJsUndefined);
            changing(module)->promise = promise;
        }
        return record->promise;
    }
    bool evaluated = record->status == ModuleStatus_EvaluatingAsync || record->status == ModuleStatus_Evaluated;
    if (evaluated && record->cycleRoot != nullptr) {
        module = record->cycleRoot;
        record = recordOf(module);
    }
    if (record->promise != nullptr)
        return record->promise;
    JsInternalObject* promise = jsPromiseCreate(realm);
    changing(module)->promise = promise;
    RawArray<JsObject*> stack{};
    uint32_t index = 0;
    if (!innerEvaluate(realm, module, &stack, &index)) {
        if (heap->terminating) {
            stack.reset();
            return promise;
        }
        PrJsValue error = jsExceptionTake(heap);
        for (uint32_t i = 0; i < stack.count; ++i) {
            Record* failed = changing(stack.data[i]);
            failed->status = ModuleStatus_Evaluated;
            failed->error = error;
            failed->hasError = true;
        }
        jsPromiseReject(realm, promise, error);
    } else if (record->asyncOrder == kOrderUnset || record->asyncOrder == kOrderDone) {
        jsPromiseResolve(realm, promise, kJsUndefined);
    }
    stack.reset();
    return promise;
}

// ContinueDynamicImport's reactions (ecma262/#sec-ContinueDynamicImport), by the magic: 0 for the evaluation's
// fulfillment, which fulfills the import with the module's namespace, and 1 for its rejection. Each holds import()'s
// promise in its target and the module in its home.
bool importEvaluated(JsCallInfo* call) {
    JsInternalObject* promise = jsAs<JsInternalObject>(call->callee->target);
    call->result = kJsUndefined;
    if (call->callee->magic == 1) {
        jsPromiseReject(call->realm, promise, jsArg(call, 0));
        return true;
    }
    // A namespace whose search of the exports throws rejects the import.
    JsObject* ns = moduleNamespace(call->realm, call->callee->home);
    if (ns == nullptr) {
        if (call->realm->heap->terminating)
            return false;
        jsPromiseReject(call->realm, promise, jsExceptionTake(call->realm->heap));
        return true;
    }
    return jsPromiseResolve(call->realm, promise, jsCellValue(ns));
}

// The record of a module's namespace object.
JsObject* moduleOfNamespace(const JsObject* ns) {
    return jsAs<JsInternalObject>(ns)->home;
}

// The index of a key among the namespace's export names, or kJsNone.
uint32_t exportIndex(const JsObject* ns, JsKey key) {
    const Record* record = recordOf(moduleOfNamespace(ns));
    uint32_t found = record->namespaceIndex.find(jsKeyTableKey(key));
    return found != kArrayMissing ? record->namespaceIndex.values.data[found] : kJsNone;
}

bool isToStringTag(const JsHeap* heap, JsKey key) {
    JsKey tag = jsWellKnownKey(heap, JsWellKnown_ToStringTag);
    return !key.isIndex && key.value == tag.value;
}

bool isSymbol(JsKey key) {
    return !key.isIndex && jsNameIsSymbol(key.value);
}

} // namespace

JsObject* PR_NULLABLE jsModuleOf(JsRealm* realm, uint32_t number) {
    if (realm->modules == nullptr || number >= jsAs<JsArrayObject>(realm->modules)->length)
        return nullptr;
    return jsObjectOf(jsAs<JsArrayObject>(realm->modules)->elements.data[number]);
}

uint32_t jsModuleNumber(const JsObject* module) {
    return recordOf(module)->number;
}

void jsModuleAdopt(JsCode* code, JsObject* module) {
    RawArray<JsCode*> codes{};
    codes.push(code);
    while (codes.count != 0) {
        JsCode* at = codes.last();
        codes.pop();
        jsWriteBarrier(at);
        at->module = module;
        for (uint32_t i = 0; i < at->functions.count; ++i)
            codes.push(at->functions.data[i]);
    }
    codes.reset();
}

bool jsModuleGetImport(JsRealm* realm, JsObject* module, uint32_t index, PrJsValue* out) {
    const Record* record = recordOf(module);
    return bindingValue(realm, record->imports.data[index], record->info.imports.data[index].local, out);
}

JsObject* jsModuleImportMeta(JsRealm* realm, JsObject* module) {
    if (JsObject* meta = recordOf(module)->meta)
        return meta;
    JsObject* meta = jsObjectCreate(realm->heap, nullptr, JsObjectClass_Plain);
    changing(module)->meta = meta;
    const PrJsModuleHost& host = realm->moduleHost;
    if (host.meta != nullptr)
        host.meta(host.context, static_cast<PrJsRealm*>(realm), recordOf(module)->number,
            static_cast<PrJsObject*>(meta));
    return meta;
}

JsInternalObject* jsModuleImport(JsRealm* realm, JsObject* PR_NULLABLE module, JsString* PR_NULLABLE name,
        PrJsValue specifier, PrJsValue options) {
    JsHeap* heap = realm->heap;
    JsInternalObject* promise = jsPromiseCreate(realm);
    JsString* text = nullptr;
    if (!jsToString(realm, specifier, &text)) {
        rejectPending(realm, promise);
        return promise;
    }
    jsScopeKeep(heap, jsCellValue(text));
    // The options' with object, whose attributes are strings, and whose only attribute is type.
    JsString* type = nullptr;
    if (!jsIsUndefined(options)) {
        PrJsValue attributes = kJsUndefined;
        RawArray<JsKey> keys{};
        bool ok = jsObjectOf(options) != nullptr ||
            jsThrow(realm, PrJsErrorKind_TypeError, "import()'s options are not an object");
        ok = ok && jsGet(realm, options, jsKeyName(jsNameFromText(heap, "with")), &attributes);
        if (ok && !jsIsUndefined(attributes)) {
            JsObject* object = jsObjectOf(attributes);
            ok = object != nullptr || jsThrow(realm, PrJsErrorKind_TypeError, "import()'s with is not an object");
            ok = ok && jsOwnKeysFiltered(realm, object, JsKeyFilter(JsKeyFilter_Strings | JsKeyFilter_Enumerable), &keys);
            for (uint32_t i = 0; ok && i < keys.count; ++i) {
                PrJsValue value = kJsUndefined;
                ok = jsGet(realm, attributes, keys.data[i], &value);
                if (ok && jsStringOf(value) == nullptr)
                    ok = jsThrow(realm, PrJsErrorKind_TypeError, "an import attribute's value is not a string");
                if (ok && !keys.data[i].isIndex && keys.data[i].value == jsNameFromText(heap, "type"))
                    type = jsStringOf(value);
            }
            for (uint32_t i = 0; ok && i < keys.count; ++i) {
                if (keys.data[i].isIndex || keys.data[i].value != jsNameFromText(heap, "type"))
                    ok = jsThrow(realm, PrJsErrorKind_SyntaxError, "an import attribute is not supported");
            }
        }
        keys.reset();
        if (!ok) {
            rejectPending(realm, promise);
            return promise;
        }
    }
    const PrJsModuleHost& host = realm->moduleHost;
    if (host.import == nullptr) {
        jsThrow(realm, PrJsErrorKind_TypeError, "the realm cannot import modules");
        rejectPending(realm, promise);
        return promise;
    }
    if (realm->imports == nullptr)
        realm->imports = jsArrayCreate(heap, realm, 0);
    JsArrayObject* imports = jsAs<JsArrayObject>(realm->imports);
    uint32_t request = imports->length;
    if (realm->importsFree.count != 0) {
        request = realm->importsFree.last();
        realm->importsFree.pop();
        jsWriteBarrier(imports);
        imports->elements.data[request] = jsCellValue(promise);
    } else {
        jsArrayPush(imports, jsCellValue(promise));
    }
    uint32_t referrer = module != nullptr ? recordOf(module)->number : kPrJsNoModule;
    PrStringView referrerName = module != nullptr ? viewOf(recordOf(module)->name) : viewOf(name);
    host.import(host.context, static_cast<PrJsRealm*>(realm), referrer, referrerName, jsStringView(text), typeOf(type), request);
    return promise;
}

bool jsModuleResume(JsRealm* realm, JsInternalObject* state, PrJsValue value, uint8_t mode) {
    return runAsyncBody(realm, state, value, mode);
}

void jsModuleMark(JsHeap* heap, JsInternalObject* module) {
    const Record* record = static_cast<const Record*>(module->nativeContext);
    if (record == nullptr)
        return;
    jsMarkCell(heap, record->name);
    for (uint32_t i = 0; i < record->requests.count; ++i) {
        jsMarkCell(heap, record->requests.data[i].specifier);
        jsMarkCell(heap, record->requests.data[i].type);
        jsMarkCell(heap, record->requests.data[i].module);
    }
    for (uint32_t i = 0; i < record->imports.count; ++i)
        jsMarkCell(heap, record->imports.data[i].module);
    for (uint32_t i = 0; i < record->namespaceBindings.count; ++i)
        jsMarkCell(heap, record->namespaceBindings.data[i].module);
    for (uint32_t i = 0; i < record->asyncParents.count; ++i)
        jsMarkCell(heap, record->asyncParents.data[i]);
    jsMarkCell(heap, record->function);
    jsMarkCell(heap, record->state);
    jsMarkCell(heap, record->environment);
    jsMarkCell(heap, record->ns);
    jsMarkCell(heap, record->meta);
    jsMarkCell(heap, record->promise);
    jsMarkCell(heap, record->cycleRoot);
    jsMarkValue(heap, record->error);
    jsMarkValue(heap, record->value);
}

void jsModuleFinalize(JsInternalObject* module) {
    Record* record = static_cast<Record*>(module->nativeContext);
    if (record == nullptr)
        return;
    record->requests.reset();
    jsModuleInfoReset(&record->info);
    record->imports.reset();
    record->asyncParents.reset();
    record->namespaceNames.reset();
    record->namespaceKeys.reset();
    record->namespaceIndex.reset();
    record->namespaceBindings.reset();
    prMemoryFree(record);
    module->nativeContext = nullptr;
}

bool jsIsModuleNamespace(const JsObject* object) {
    if (object->objectClass != JsObjectClass_Proxy)
        return false;
    const JsObject* home = jsAs<JsInternalObject>(object)->home;
    return home != nullptr && home->objectClass == JsObjectClass_Module;
}

bool jsModuleNamespaceGetOwnProperty(JsRealm* realm, JsObject* ns, JsKey key, JsDescriptor* out) {
    *out = {};
    if (isSymbol(key)) {
        if (isToStringTag(realm->heap, key)) {
            *out = {
                .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
                    JsDescriptorField_Configurable,
            };
            out->value = jsCellValue(jsStringFromText(realm->heap, "Module"));
        }
        return true;
    }
    PrJsValue value = kJsUndefined;
    if (exportIndex(ns, key) == kJsNone)
        return true;
    if (!jsModuleNamespaceGet(realm, ns, key, &value))
        return false;
    *out = {
        .fields = JsDescriptorField_Value | JsDescriptorField_Writable | JsDescriptorField_Enumerable |
            JsDescriptorField_Configurable,
        .writable = true,
        .enumerable = true,
        .configurable = false,
        .value = value,
    };
    return true;
}

bool jsModuleNamespaceDefineOwnProperty(JsRealm* realm, JsObject* ns, JsKey key, const JsDescriptor& descriptor, bool* done) {
    *done = false;
    JsDescriptor current = {};
    if (!jsModuleNamespaceGetOwnProperty(realm, ns, key, &current))
        return false;
    if (isSymbol(key)) {
        *done = current.fields != 0 && jsIsCompatiblePropertyDescriptor(false, descriptor, current);
        return true;
    }
    if (current.fields == 0 || (descriptor.has(JsDescriptorField_Configurable) && descriptor.configurable) ||
            (descriptor.has(JsDescriptorField_Enumerable) && !descriptor.enumerable) || descriptor.isAccessor() ||
            (descriptor.has(JsDescriptorField_Writable) && !descriptor.writable))
        return true;
    *done = !descriptor.has(JsDescriptorField_Value) || jsSameValue(descriptor.value, current.value);
    return true;
}

bool jsModuleNamespaceHas(JsRealm* realm, JsObject* ns, JsKey key, bool* out) {
    *out = isSymbol(key) ? isToStringTag(realm->heap, key) : exportIndex(ns, key) != kJsNone;
    return true;
}

bool jsModuleNamespaceGet(JsRealm* realm, JsObject* ns, JsKey key, PrJsValue* out) {
    *out = kJsUndefined;
    if (isSymbol(key)) {
        if (isToStringTag(realm->heap, key))
            *out = jsCellValue(jsStringFromText(realm->heap, "Module"));
        return true;
    }
    uint32_t index = exportIndex(ns, key);
    if (index == kJsNone)
        return true;
    const Record* record = recordOf(moduleOfNamespace(ns));
    return bindingValue(realm, record->namespaceBindings.data[index], record->namespaceNames.data[index], out);
}

bool jsModuleNamespaceDelete(JsRealm* realm, JsObject* ns, JsKey key, bool* done) {
    if (isSymbol(key))
        *done = !isToStringTag(realm->heap, key);
    else
        *done = exportIndex(ns, key) == kJsNone;
    return true;
}

bool jsModuleNamespaceOwnKeys(JsRealm* realm, JsObject* ns, RawArray<JsKey>* out) {
    const Record* record = recordOf(moduleOfNamespace(ns));
    for (uint32_t i = 0; i < record->namespaceKeys.count; ++i)
        out->push(record->namespaceKeys.data[i]);
    out->push(jsWellKnownKey(realm->heap, JsWellKnown_ToStringTag));
    return true;
}

} // namespace pr_impl

using namespace pr_impl;

void prJsRealmSetModuleHost(PrJsRealm* realm, const PrJsModuleHost* host) {
    realm->moduleHost = *host;
}

uint32_t prJsModuleParse(PrJsRealm* realm, PrStringView source, PrStringView name, uint32_t firstLine) {
    JsHeap* heap = realm->heap;
    JsTree tree = {};
    JsSourceError error = {};
    JsString* nameString = jsStringFromText(heap, name);
    JsModuleInfo info = {};
    bool ok = jsParseModule(heap, source, firstLine, &tree, &error);
    JsCode* code = ok ? jsCompileModule(realm, &tree, nameString, &info, &error) : nullptr;
    if (code == nullptr) {
        jsThrowSourceError(realm, &error, nameString);
        jsModuleInfoReset(&info);
        jsTreeReset(&tree);
        return kPrJsNoModule;
    }
    jsSourceErrorReset(&error);
    JsObject* module = createModule(realm, nameString);
    Record* record = recordOf(module);
    for (uint32_t i = 0; i < tree.requests.count; ++i) {
        const JsModuleRequest& request = tree.requests.data[i];
        JsString* specifier = jsStringFromText(heap, jsTreeString(&tree, request.specifier));
        JsString* type = request.type != kJsNone ? jsStringFromText(heap, jsTreeString(&tree, request.type)) : nullptr;
        record->requests.push({specifier, type, nullptr});
    }
    jsTreeReset(&tree);
    record->info = info;
    record->imports.resize(info.imports.count);
    for (uint32_t i = 0; i < record->imports.count; ++i)
        record->imports.data[i] = {Resolution::None, nullptr, 0};
    record->function = jsFunctionCreate(realm, code, nullptr);
    record->hasTla = (code->flags & JsCodeFlag_Async) != 0;
    jsModuleAdopt(code, module);
    return record->number;
}

uint32_t prJsModuleCreateDefault(PrJsRealm* realm, PrStringView name, PrJsValue value) {
    JsObject* module = createModule(realm, jsStringFromText(realm->heap, name));
    Record* record = recordOf(module);
    record->value = value;
    record->status = ModuleStatus_Evaluated;
    return record->number;
}

uint32_t prJsModuleRequestCount(PrJsRealm* realm, uint32_t module) {
    return recordOf(jsModuleOf(realm, module))->requests.count;
}

PrStringView prJsModuleRequestSpecifier(PrJsRealm* realm, uint32_t module, uint32_t index) {
    return viewOf(recordOf(jsModuleOf(realm, module))->requests.data[index].specifier);
}

PrStringView prJsModuleRequestType(PrJsRealm* realm, uint32_t module, uint32_t index) {
    return typeOf(recordOf(jsModuleOf(realm, module))->requests.data[index].type);
}

bool prJsModuleLink(PrJsRealm* realm, uint32_t module) {
    return link(realm, jsModuleOf(realm, module));
}

PrJsObject* PR_NULLABLE prJsModuleEvaluate(PrJsRealm* realm, uint32_t module) {
    JsHeap* heap = realm->heap;
    JsRealm* outer = jsEnter(heap, realm);
    JsInternalObject* promise = evaluate(realm, jsModuleOf(realm, module));
    heap->entryRealm = outer;
    if (heap->hasException && heap->terminating)
        return nullptr;
    jsScopeKeep(heap, jsCellValue(promise));
    return static_cast<PrJsObject*>(static_cast<JsObject*>(promise));
}

bool prJsImportFinish(PrJsRealm* realm, uint32_t request, uint32_t module, PrJsValue error) {
    JsHeap* heap = realm->heap;
    JsArrayObject* imports = jsAs<JsArrayObject>(realm->imports);
    PR_ASSERT(imports != nullptr && request < imports->length);
    JsObject* pending = jsObjectOf(imports->elements.data[request]);
    PR_ASSERT(pending != nullptr);
    JsInternalObject* promise = jsAs<JsInternalObject>(pending);
    jsScopeKeep(heap, jsCellValue(promise));
    jsWriteBarrier(imports);
    imports->elements.data[request] = kJsUndefined;
    realm->importsFree.push(request);
    JsObject* loaded = module != kPrJsNoModule ? jsModuleOf(realm, module) : nullptr;
    if (loaded == nullptr) {
        jsPromiseReject(realm, promise, error);
        return true;
    }
    // ContinueDynamicImport (ecma262/#sec-ContinueDynamicImport): link, evaluate, and then fulfill with the namespace.
    // Evaluating runs the module's script, in the realm, as prJsModuleEvaluate does.
    JsRealm* outer = jsEnter(heap, realm);
    if (!link(realm, loaded)) {
        rejectPending(realm, promise);
        heap->entryRealm = outer;
        return !heap->terminating;
    }
    JsInternalObject* evaluated = evaluate(realm, loaded);
    JsNativeObject* onFulfilled = jsNativeCreate(realm, "", 1, importEvaluated, 0);
    onFulfilled->target = promise;
    onFulfilled->home = loaded;
    JsNativeObject* onRejected = jsNativeCreate(realm, "", 1, importEvaluated, 1);
    onRejected->target = promise;
    jsPromiseThen(realm, evaluated, jsCellValue(onFulfilled), jsCellValue(onRejected));
    heap->entryRealm = outer;
    return !(heap->hasException && heap->terminating);
}
