// The heap and its collector, over a document of counted nodes and a store of counted objects, each made here as a host
// of script would make them.

#include "pr/array.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/js.h"
#include "pr/js_class.h"
#include "pr/string.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

extern "C" int prTestJsCApi(void);

namespace pr_impl {

namespace {

// A tree of nodes, counted as one unit, as the DOM counts its trees: the tree's count is the sum of its nodes' counts
// and of the holds on the tree itself. A tree whose count reaches zero is freed, which the test sees as `freed`.
struct Tree {
    uint32_t references;
    bool freed;
};

struct Node {
    Tree* tree;
    uint32_t references;
    PrJsSlot listener;
};

void nodeRetain(void* handle) {
    Node* node = static_cast<Node*>(handle);
    ++node->references;
    ++node->tree->references;
}

void nodeRelease(void* handle) {
    Node* node = static_cast<Node*>(handle);
    --node->references;
    if (--node->tree->references == 0)
        node->tree->freed = true;
}

bool treeHeld(const void* root, uint32_t wrappers, const PrJsHeap*) {
    return static_cast<const Tree*>(root)->references > wrappers;
}

const PrJsOpaqueRootKind kTreeRoot = {.heldFn = treeHeld};

PrJsOpaqueRoot nodeRoot(void* handle) {
    return {.identity = static_cast<Node*>(handle)->tree, .kind = &kTreeRoot};
}

void nodeTrace(void* handle, PrJsTracer* tracer) {
    prJsTracerVisit(tracer, static_cast<Node*>(handle)->listener.value);
}

const PrJsHostClass kNodeClass = {
    .name = "Node",
    .retainFn = nodeRetain,
    .releaseFn = nodeRelease,
    .rootFn = nodeRoot,
    .traceFn = nodeTrace,
};

// Moves `node` to another tree, as reparenting does, with the counts that it holds.
void reparent(Node* node, Tree* to) {
    node->tree->references -= node->references;
    to->references += node->references;
    node->tree = to;
}

// A store, which is its own root: a host function in it holds a script function in a slot, as an instance's import
// does.
struct Store {
    uint32_t references;
    bool freed;
    PrJsSlot import;
};

void storeRetain(void* handle) {
    ++static_cast<Store*>(handle)->references;
}

void storeRelease(void* handle) {
    Store* store = static_cast<Store*>(handle);
    if (--store->references == 0)
        store->freed = true;
}

bool storeHeld(const void* root, uint32_t wrappers, const PrJsHeap*) {
    return static_cast<const Store*>(root)->references > wrappers;
}

const PrJsOpaqueRootKind kStoreRoot = {.heldFn = storeHeld};

void storeTrace(void* handle, PrJsTracer* tracer) {
    prJsTracerVisit(tracer, static_cast<Store*>(handle)->import.value);
}

const PrJsHostClass kStoreClass = {
    .name = "Store",
    .retainFn = storeRetain,
    .releaseFn = storeRelease,
    .rootKind = &kStoreRoot,
    .traceFn = storeTrace,
};

// Runs `source` in `realm`, and returns its completion as text, or the exception's.
String run(PrJsRealm* realm, PrStringView source) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue value = prJsUndefined();
    if (!prJsEvaluate(realm, source, "test", 1, &value))
        value = prJsExceptionTake(heap);
    PrStringView text = "";
    if (!prJsValueToString(realm, value, &text))
        prJsExceptionTake(heap);
    String result = String(text);
    prJsScopeEnd(heap, scope);
    return result;
}

// Collects, then runs the jobs that the collection queued.
void collectAndSettle(PrJsHeap* heap) {
    prJsHeapCollect(heap);
    while (prJsHeapRunJob(heap, nullptr))
        CHECK(!prJsExceptionPending(heap));
}

// A getter of the lazily made classes' tests, which gives the number in its context.
bool numberGetter(void* PR_NULLABLE context, PrJsCall* call) {
    return prJsCallReturn(call, prJsNumber(double(uintptr_t(context))));
}

void noRelease(void*) {}

const PrJsHostClass kBaseClass = {.name = "Base", .releaseFn = noRelease};
const PrJsHostClass kDerivedClass = {.name = "Derived", .parent = &kBaseClass, .releaseFn = noRelease};

const PrJsMember kBaseMembers[] = {
    {.kind = PrJsMemberKind_Accessor, .attributes = PrJsAttribute_Accessor, .name = "base", .function = numberGetter},
};

// Defines Base and Derived, which extends it, in the realm, as a host defines its classes.
void defineLazyClasses(PrJsRealm* realm) {
    const PrJsClassDesc base = {
        .name = "Base",
        .hostClass = &kBaseClass,
        .members = kBaseMembers,
        .memberCount = countOf(kBaseMembers),
    };
    prJsRealmDefineClass(realm, &base, reinterpret_cast<void*>(uintptr_t(1)));
    const PrJsClassDesc derived = {.name = "Derived", .parent = "Base", .hostClass = &kDerivedClass};
    prJsRealmDefineClass(realm, &derived, nullptr);
    // An extension's names may not outlive the call, as names that the host computes do not.
    char name[] = "extra";
    const PrJsMember extra[] = {
        {
            .kind = PrJsMemberKind_Accessor,
            .attributes = PrJsAttribute_Accessor,
            .name = {name, 5},
            .function = numberGetter,
        },
    };
    prJsRealmExtendClass(realm, "Derived", extra, countOf(extra), reinterpret_cast<void*>(uintptr_t(2)));
    name[0] = 'X';
}

// Counts the realms whose freed functions ran.
void countFreed(void* PR_NULLABLE context) {
    ++*static_cast<uint32_t*>(context);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("an object with [[IsHTMLDDA]] is undefined to typeof, false to ToBoolean, and == to undefined and null") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* all = prJsObjectCreate(heap);
    prJsObjectSetHtmlDda(all);
    CHECK(prJsValueSetProperty(realm, prJsObjectValue(prJsRealmGlobal(realm)), "all", prJsObjectValue(all), true));
    PrJsValue value = prJsUndefined();
    CHECK(prJsEvaluate(realm, "[typeof all, !all, all == null, all == undefined, all === undefined, (all ?? 1) === all] + ''",
        "test", 1, &value));
    PrStringView text = {};
    CHECK(prJsValueToString(realm, value, &text));
    CHECK(text == "undefined,true,true,true,false,true");
    prJsScopeEnd(heap, scope);
    prJsHeapDestroy(heap);
}

TEST_CASE("a function made from text takes parameters that end in a comment, and keeps its body's lines") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue function = prJsUndefined();
    CHECK(prJsFunctionCreate(realm, "a, // the first\nb", "\nreturn a + b + ':' + new Error().stack.match(/:(\\d+)/)[1];",
        nullptr, 0, "made", 7, &function));
    const PrJsValue args[] = {prJsNumber(1), prJsNumber(2)};
    PrJsValue result = prJsUndefined();
    CHECK(prJsCall(realm, function, prJsUndefined(), args, 2, &result));
    PrStringView text = {};
    CHECK(prJsValueToString(realm, result, &text));
    CHECK(text == "3:8");
    prJsScopeEnd(heap, scope);
    prJsHeapDestroy(heap);
}

TEST_CASE("objects that nothing reaches are freed, and a root keeps what it reaches") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* kept = prJsObjectCreate(heap);
    PrJsObject* child = prJsObjectCreate(heap);
    prJsObjectDefine(heap, kept, "child", prJsObjectValue(child), PrJsAttribute_All);
    prJsObjectDefine(heap, child, "parent", prJsObjectValue(kept), PrJsAttribute_All);
    prJsObjectDefine(heap, child, "n", prJsNumber(4), PrJsAttribute_All);
    prJsObjectCreate(heap);
    PrJsRoot* root = prJsRootCreate(heap, prJsObjectValue(kept));
    prJsScopeEnd(heap, scope);

    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == 2);
    CHECK(prJsHeapStats(heap).freed == 1);
    CHECK(prJsValueNumber(prJsObjectOwnProperty(heap, child, "n")) == 4);

    prJsRootDestroy(root);
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == 0);
    prJsHeapDestroy(heap);
}

TEST_CASE("a registry's cell whose target died stays until its cleanup, and unregistering it then removes it") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    CHECK(run(realm, "var held = []; var token = {}; var registry = new FinalizationRegistry(h => held.push(h));"
        "registry.register({}, 'a', token); registry.register({}, 'b'); 0") == "0");
    prJsHeapCollect(heap);
    CHECK(run(realm, "registry.unregister(token)") == "true");
    while (prJsHeapRunJob(heap, nullptr)) {
    }
    CHECK(run(realm, "held.join()") == "b");
    prJsHeapDestroy(heap);
}

TEST_CASE("a weak reference's target lives until the host clears the kept objects, if the host clears them") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    prJsHeapSetHostClearsKeptObjects(heap, true);
    CHECK(run(realm, "var ref = new WeakRef({}); var again = []; Promise.resolve().then(() => again.push(ref.deref())); 0") ==
        "0");
    prJsHeapCollect(heap);
    CHECK(prJsHeapJobsQueued(heap));
    while (prJsHeapRunJob(heap, nullptr)) {
    }
    CHECK(!prJsHeapJobsQueued(heap));
    prJsHeapCollect(heap);
    CHECK(run(realm, "typeof again[0] + ' ' + typeof ref.deref()") == "object object");
    prJsHeapClearKeptObjects(heap);
    prJsHeapCollect(heap);
    CHECK(run(realm, "typeof ref.deref()") == "object");
    prJsHeapClearKeptObjects(heap);
    CHECK(run(realm, "again.length = 0") == "0");
    prJsHeapClearKeptObjects(heap);
    prJsHeapCollect(heap);
    CHECK(run(realm, "typeof ref.deref()") == "undefined");
    prJsHeapDestroy(heap);
}

TEST_CASE("a class that a realm makes when it is first needed looks to script as if it were made at once") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    defineLazyClasses(realm);
    CHECK(run(realm, "var d = Object.getOwnPropertyDescriptor(globalThis, 'Derived'); "
        "[typeof d.value, d.writable, d.enumerable, d.configurable, Derived.name, "
        "Object.getPrototypeOf(Derived) === Base].join()") == "function,true,false,true,Derived,true");
    CHECK(run(realm, "Object.getOwnPropertyDescriptor(Derived.prototype, 'extra') !== undefined") == "true");
    CHECK(run(realm, "Object.getOwnPropertyNames(globalThis).filter(n => n == 'Base' || n == 'Derived').join()") ==
        "Base,Derived");
    // An assignment replaces the class's property before the class is made, as it would replace its constructor.
    PrJsRealm* other = prJsRealmCreate(heap, nullptr);
    defineLazyClasses(other);
    CHECK(run(other, "Base = 5; delete globalThis.Derived; [Base, typeof Derived].join()") == "5,undefined");
    // Wrapping a handle makes its class, and the classes that it extends, still.
    uint32_t scope = prJsScopeBegin(heap);
    static int handle = 0;
    PrJsObject* wrapper = prJsWrap(other, &kDerivedClass, &handle);
    prJsValueSetProperty(other, prJsObjectValue(prJsRealmGlobal(other)), "wrapped", prJsObjectValue(wrapper), true);
    prJsScopeEnd(heap, scope);
    CHECK(run(other, "[wrapped.base, wrapped.extra, Object.prototype.toString.call(wrapped)].join()") ==
        "1,2,[object Derived]");
    prJsHeapDestroy(heap);
}

TEST_CASE("a realm that the host released is freed once nothing reaches it") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    uint32_t freed = 0;
    const PrJsRealmDesc counted = {.hostContext = &freed, .freedFn = countFreed};
    PrJsRealm* realm = prJsRealmCreate(heap, &counted);
    prJsHeapCollect(heap);
    CHECK(freed == 0);
    prJsRealmRelease(realm);
    prJsHeapCollect(heap);
    CHECK(freed == 1);
    CHECK(prJsHeapStats(heap).objects == 0);
    prJsHeapDestroy(heap);
}

TEST_CASE("a released realm lives while another realm reaches its function, or a job of it waits") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    uint32_t freed = 0;
    PrJsRealm* main = prJsRealmCreate(heap, nullptr);
    const PrJsRealmDesc counted = {.hostContext = &freed, .freedFn = countFreed};
    PrJsRealm* other = prJsRealmCreate(heap, &counted);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue function = prJsUndefined();
    REQUIRE(prJsEvaluate(other, "(function () { return [] instanceof Array })", "other", 1, &function));
    prJsValueSetProperty(main, prJsObjectValue(prJsRealmGlobal(main)), "kept", function, true);
    prJsScopeEnd(heap, scope);
    prJsRealmRelease(other);
    prJsHeapCollect(heap);
    CHECK(freed == 0);
    // The function runs in its realm, whose intrinsics lived with it.
    scope = prJsScopeBegin(heap);
    PrJsValue value = prJsUndefined();
    REQUIRE(prJsEvaluate(main, "String(kept())", "main", 1, &value));
    PrStringView text = {};
    REQUIRE(prJsValueToString(main, value, &text));
    CHECK(text == "true");
    prJsScopeEnd(heap, scope);

    // A job keeps its realm until it runs.
    scope = prJsScopeBegin(heap);
    REQUIRE(prJsEvaluate(main, "kept", "main", 1, &function));
    prJsRealmEnqueueCall(other, function);
    REQUIRE(prJsEvaluate(main, "kept = undefined", "main", 1, nullptr));
    prJsScopeEnd(heap, scope);
    prJsHeapCollect(heap);
    CHECK(freed == 0);
    while (prJsHeapRunJob(heap, nullptr)) {
    }
    prJsHeapCollect(heap);
    CHECK(freed == 1);
    prJsHeapDestroy(heap);
}

// A host's queue of jobs (PrJsEnqueueJobFn), which holds them until the test runs or drops them.
struct HostJobs {
    Array<PrJsJob*> jobs;

    static void enqueue(void* PR_NULLABLE context, PrJsJob* job) {
        static_cast<HostJobs*>(context)->jobs.push(job);
    }
};

TEST_CASE("a host's queue holds the heap's jobs, of their kinds, and runs or drops them in its own order") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    HostJobs host;
    prJsHeapSetEnqueueJobFn(heap, HostJobs::enqueue, &host);
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    CHECK(run(realm, "globalThis.log = []; Promise.resolve().then(() => log.push('a'));"
        " Promise.resolve().then(() => log.push('b')); 0") == "0");
    REQUIRE(host.jobs.count() == 2);
    CHECK(prJsHeapJobsQueued(heap));
    // The host runs the second first, and the heap keeps what the first reads until it runs.
    prJsHeapCollect(heap);
    uint32_t scope = prJsScopeBegin(heap);
    CHECK(prJsJobKind(host.jobs[1]) == PrJsJobKind_Promise);
    CHECK(prJsJobRealm(host.jobs[1]) == realm);
    prJsJobRun(host.jobs[1]);
    prJsJobRun(host.jobs[0]);
    prJsScopeEnd(heap, scope);
    host.jobs.clear();
    CHECK(!prJsHeapJobsQueued(heap));
    CHECK(run(realm, "log.join()") == "b,a");

    // A registry's cleanup is a job of its own kind, and a job that the host drops never runs.
    CHECK(run(realm, "globalThis.registry = new FinalizationRegistry(held => log.push(held));"
        " registry.register({}, 'gone'); 0") == "0");
    prJsHeapCollect(heap);
    REQUIRE(host.jobs.count() == 1);
    CHECK(prJsJobKind(host.jobs[0]) == PrJsJobKind_FinalizationRegistryCleanup);
    prJsJobDrop(host.jobs[0]);
    host.jobs.clear();
    CHECK(run(realm, "log.join()") == "b,a");

    // A job that the host still holds as the heap goes has no realm, and only frees.
    CHECK(run(realm, "Promise.resolve().then(() => log.push('c')); 0") == "0");
    REQUIRE(host.jobs.count() == 1);
    prJsHeapDestroy(heap);
    CHECK(prJsJobRealm(host.jobs[0]) == nullptr);
    prJsJobRun(host.jobs[0]);
}

TEST_CASE("a job that a dropped job queues as its heap goes is dropped at once, and no queue holds it") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    HostJobs host;
    prJsHeapSetEnqueueJobFn(heap, HostJobs::enqueue, &host);
    static struct {
        PrJsRealm* realm;
        String log;
    } state;
    state.realm = prJsRealmCreate(heap, nullptr);
    state.log.clear();
    PrJsJobFn ran = [](void* PR_NULLABLE) { state.log.append('r'); };
    PrJsJobFn firstDropped = [](void* PR_NULLABLE) {
        state.log.append('1');
        // The drop of the job that it queues is called at once, as the heap goes.
        prJsRealmEnqueueJob(state.realm, [](void* PR_NULLABLE) { state.log.append('r'); },
            [](void* PR_NULLABLE) { state.log.append('2'); }, nullptr);
    };
    prJsRealmEnqueueJob(state.realm, ran, firstDropped, nullptr);
    REQUIRE(host.jobs.count() == 1);
    prJsHeapDestroy(heap);
    CHECK(state.log == "12");
    CHECK(host.jobs.count() == 1);
    prJsJobDrop(host.jobs[0]);
}

TEST_CASE("a released realm that only old objects reach keeps what its fields hold through minor collections") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* main = prJsRealmCreate(heap, nullptr);
    PrJsRealm* other = prJsRealmCreate(heap, nullptr);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue functions = prJsUndefined();
    REQUIRE(prJsEvaluate(other, "var count = 0; [() => /(b)/.exec('a'.repeat(99) + 'b' + ++count) !== null,"
        " () => RegExp.input]", "other", 1, &functions));
    prJsValueSetProperty(main, prJsObjectValue(prJsRealmGlobal(main)), "functions", functions, true);
    prJsScopeEnd(heap, scope);
    prJsRealmRelease(other);
    // The functions are old, and the realm's RegExp.input, which only they reach, takes a young string.
    prJsHeapCollect(heap);
    CHECK(run(main, "functions[0](); let a; for (let i = 0; i < 300000; i++) a = {i}; functions[1]().slice(98)") == "ab1");
    prJsHeapDestroy(heap);
}

TEST_CASE("a value that a scope keeps outlives the holder that it was read from, until the scope ends") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    uint32_t outer = prJsScopeBegin(heap);
    PrJsObject* holder = prJsObjectCreate(heap);
    uint32_t made = prJsScopeBegin(heap);
    prJsObjectDefine(heap, holder, "held", prJsObjectValue(prJsObjectCreate(heap)), PrJsAttribute_All);
    prJsScopeEnd(heap, made);
    prJsHeapCollect(heap);
    uint32_t live = prJsHeapStats(heap).objects;
    uint32_t kept = prJsScopeBegin(heap);
    prJsScopeKeep(heap, prJsObjectOwnProperty(heap, holder, "held"));
    prJsObjectDefine(heap, holder, "held", prJsUndefined(), PrJsAttribute_All);
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == live);
    prJsScopeEnd(heap, kept);
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == live - 1);
    prJsScopeEnd(heap, outer);
    prJsRealmRelease(realm);
    prJsHeapDestroy(heap);
}

TEST_CASE("a realm that the host released and that lives at the heap's end is freed with the heap") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    uint32_t freed = 0;
    const PrJsRealmDesc counted = {.hostContext = &freed, .freedFn = countFreed};
    // The realm that the host still holds at the heap's end.
    prJsRealmCreate(heap, &counted);
    PrJsRealm* released = prJsRealmCreate(heap, &counted);
    prJsRealmRetain(released);
    prJsRealmRelease(released);
    prJsRealmRelease(released);
    REQUIRE(prJsEvaluate(released, "globalThis.self = globalThis", "released", 1, nullptr));
    prJsHeapDestroy(heap);
    // The heap frees the realm that the host holds without its freed function, as the host frees what it holds.
    CHECK(freed == 1);
}

TEST_CASE("a listener that closes over its node lives while C holds the tree, and is freed with it") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    prJsHeapCollect(heap);
    uint32_t intrinsics = prJsHeapStats(heap).objects;
    Tree tree = {.references = 1};      // the document's hold on its own tree
    Node node = {.tree = &tree};

    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* wrapper = prJsWrap(realm, &kNodeClass, &node);
    PrJsObject* listener = prJsObjectCreate(heap);
    prJsObjectDefine(heap, listener, "target", prJsObjectValue(wrapper), PrJsAttribute_All);
    prJsSlotSet(heap, &node.listener, prJsObjectValue(listener));
    prJsScopeEnd(heap, scope);

    // Script reaches nothing, but C holds the tree, so an event could still reach the listener.
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == intrinsics + 2);
    CHECK(prJsValueObject(node.listener.value) == listener);
    CHECK(prJsValueObject(prJsObjectOwnProperty(heap, listener, "target")) == wrapper);

    // Once C lets go, the cycle through the slot and the wrapper's count is garbage, and the tree goes with it.
    tree.references -= 1;
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == intrinsics);
    CHECK(tree.freed);
    prJsHeapDestroy(heap);
}

TEST_CASE("a property on a node's wrapper lives while script reaches any node of its tree") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    prJsHeapCollect(heap);
    uint32_t intrinsics = prJsHeapStats(heap).objects;
    Tree tree = {};
    Node a = {.tree = &tree};
    Node b = {.tree = &tree};

    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* wrapperA = prJsWrap(realm, &kNodeClass, &a);
    prJsObjectDefine(heap, wrapperA, "expando", prJsNumber(1), PrJsAttribute_All);
    PrJsRoot* rootB = prJsRootCreate(heap, prJsObjectValue(prJsWrap(realm, &kNodeClass, &b)));
    prJsScopeEnd(heap, scope);

    prJsHeapCollect(heap);
    scope = prJsScopeBegin(heap);
    CHECK(prJsWrap(realm, &kNodeClass, &a) == wrapperA);
    CHECK(prJsValueNumber(prJsObjectOwnProperty(heap, wrapperA, "expando")) == 1);
    prJsScopeEnd(heap, scope);

    // With no wrapper of the tree reachable and nothing else holding it, the property goes, and the tree with it.
    prJsRootDestroy(rootB);
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == intrinsics);
    CHECK(tree.freed);
    prJsHeapDestroy(heap);
}

TEST_CASE("a node that moves to another tree lives by that tree") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    prJsHeapCollect(heap);
    uint32_t intrinsics = prJsHeapStats(heap).objects;
    Tree first = {.references = 1};
    Tree second = {};
    Node moved = {.tree = &first};
    Node other = {.tree = &second};

    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* wrapper = prJsWrap(realm, &kNodeClass, &moved);
    prJsObjectDefine(heap, wrapper, "expando", prJsNumber(2), PrJsAttribute_All);
    PrJsRoot* root = prJsRootCreate(heap, prJsObjectValue(prJsWrap(realm, &kNodeClass, &other)));
    prJsScopeEnd(heap, scope);

    reparent(&moved, &second);
    first.references -= 1;              // the first tree's document goes away
    prJsHeapCollect(heap);
    scope = prJsScopeBegin(heap);
    CHECK(prJsWrap(realm, &kNodeClass, &moved) == wrapper);
    prJsScopeEnd(heap, scope);

    prJsRootDestroy(root);
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == intrinsics);
    CHECK(second.freed);
    prJsHeapDestroy(heap);
}

TEST_CASE("a wrapper without state is freed, and its handle gets a new one") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    Tree tree = {.references = 1};
    Node node = {.tree = &tree};

    uint32_t scope = prJsScopeBegin(heap);
    prJsWrap(realm, &kNodeClass, &node);
    prJsScopeEnd(heap, scope);
    CHECK(node.references == 1);

    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).wrappers == 0);
    CHECK(node.references == 0);
    CHECK(!tree.freed);

    scope = prJsScopeBegin(heap);
    CHECK(prJsWrapperHandle(prJsWrap(realm, &kNodeClass, &node)) == &node);
    prJsScopeEnd(heap, scope);
    prJsHeapDestroy(heap);
    CHECK(node.references == 0);
}

TEST_CASE("a script function that a store's import holds, which closes over the store, is freed with it") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    prJsHeapCollect(heap);
    uint32_t intrinsics = prJsHeapStats(heap).objects;
    Store store = {};

    // The import's closure reaches the store's wrapper, as Emscripten's glue reaches its module's exports.
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* closure = prJsObjectCreate(heap);
    prJsObjectDefine(heap, closure, "exports", prJsObjectValue(prJsWrap(realm, &kStoreClass, &store)),
        PrJsAttribute_All);
    prJsSlotSet(heap, &store.import, prJsObjectValue(closure));
    PrJsRoot* page = prJsRootCreate(heap, prJsObjectValue(closure));
    prJsScopeEnd(heap, scope);

    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == intrinsics + 2);
    CHECK(!store.freed);

    prJsRootDestroy(page);
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).objects == intrinsics);
    CHECK(store.freed);
    prJsHeapDestroy(heap);
}

TEST_CASE("a weak map's value lives while its key does, even when the value reaches the key") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    CHECK(run(realm, "globalThis.map = new WeakMap(); globalThis.key = {};"
        "(() => { const v = {}; map.set(key, v); globalThis.kept = new WeakRef(v);"
        " const k = {}; const w = { k }; map.set(k, w); globalThis.lost = new WeakRef(w); })(); 'set'") == "set");
    prJsHeapCollect(heap);
    CHECK(run(realm, "[kept.deref() === map.get(key), lost.deref()].join()") == "true,");
    // A WeakSet and a symbol as a key follow the same rule.
    CHECK(run(realm, "globalThis.set = new WeakSet(); globalThis.sym = Symbol('s'); set.add(sym); set.add({});"
        " map.set(Symbol.for('r'), 1)") == "TypeError: the value cannot be held weakly");
    prJsHeapCollect(heap);
    CHECK(run(realm, "set.has(sym)") == "true");
    prJsHeapDestroy(heap);
}

TEST_CASE("a registry's callback takes the held values of the targets that died, in a job after the collection") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    CHECK(run(realm, "globalThis.log = []; globalThis.registry = new FinalizationRegistry(held => log.push(held));"
        "(() => { registry.register({}, 'gone'); registry.register(globalThis.alive = {}, 'alive');"
        " const token = {}; registry.register({}, 'unregistered', token); registry.unregister(token); })(); 0") == "0");
    collectAndSettle(heap);
    CHECK(run(realm, "log.join()") == "gone");
    // A target that a WeakRef read lives through the job that read it, and goes after.
    CHECK(run(realm, "(() => { const t = {}; globalThis.ref = new WeakRef(t); registry.register(t, 'ref'); })();"
        " ref.deref() !== undefined") == "true");
    collectAndSettle(heap);
    CHECK(run(realm, "log.join() + ',' + ref.deref()") == "gone,ref,undefined");
    prJsHeapDestroy(heap);
}

TEST_CASE("a wrapper that is a weak key or target keeps its identity while its root lives, and goes with it") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    PrJsRealm* realm = prJsRealmCreate(heap, nullptr);
    Tree tree = {.references = 1};
    Node node = {.tree = &tree};
    uint32_t scope = prJsScopeBegin(heap);
    prJsObjectDefine(heap, prJsRealmGlobal(realm), "node", prJsObjectValue(prJsWrap(realm, &kNodeClass, &node)),
        PrJsAttribute_All);
    prJsScopeEnd(heap, scope);
    CHECK(run(realm, "globalThis.map = new WeakMap(); map.set(node, 'v'); globalThis.ref = new WeakRef(node);"
        "globalThis.log = []; globalThis.registry = new FinalizationRegistry(h => log.push(h));"
        "registry.register(node, 'freed'); delete globalThis.node") == "true");
    // Script holds no wrapper of the tree, but C holds the tree, so the wrapper is the one script saw.
    collectAndSettle(heap);
    scope = prJsScopeBegin(heap);
    prJsObjectDefine(heap, prJsRealmGlobal(realm), "again", prJsObjectValue(prJsWrap(realm, &kNodeClass, &node)),
        PrJsAttribute_All);
    prJsScopeEnd(heap, scope);
    CHECK(run(realm, "[map.get(again), ref.deref() === again, log.length].join(); delete globalThis.again") == "true");
    CHECK(run(realm, "log.length") == "0");
    // Once C lets go of the tree, the wrapper dies: the entries go, the registry hears, and the tree is freed.
    tree.references -= 1;
    collectAndSettle(heap);
    CHECK(run(realm, "[ref.deref(), log.join()].join()") == ",freed");
    CHECK(tree.freed);
    prJsHeapDestroy(heap);
}

TEST_CASE("a collection marks a million objects") {
    PrJsHeap* heap = prJsHeapCreate(manualClock());
    constexpr uint32_t kCount = 1000000;
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* head = prJsObjectCreate(heap);
    PrJsObject* tail = head;
    for (uint32_t i = 1; i < kCount; ++i) {
        PrJsObject* next = prJsObjectCreate(heap);
        prJsObjectDefine(heap, tail, "next", prJsObjectValue(next), PrJsAttribute_All);
        tail = next;
    }
    PrJsRoot* root = prJsRootCreate(heap, prJsObjectValue(head));
    prJsScopeEnd(heap, scope);

    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).marked == kCount);
    prJsRootDestroy(root);
    prJsHeapCollect(heap);
    CHECK(prJsHeapStats(heap).freed == kCount);
    prJsHeapDestroy(heap);
}

TEST_CASE("values keep what they encode") {
    CHECK(prJsValueIsUndefined(PrJsValue{}));
    CHECK(prJsValueNumber(prJsNumber(-0.5)) == -0.5);
    double nan = prJsValueNumber(prJsNumber(kPrF64Nan));
    CHECK(nan != nan);
    CHECK(prJsValueObject(prJsNull()) == nullptr);
    CHECK(prJsValueObject(prJsNumber(16)) == nullptr);
    CHECK(prJsNull() != prJsBool(false));
}

TEST_CASE("the C API") {
    CHECK(prTestJsCApi() == 0);
}
