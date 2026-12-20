#include "pr/array.h"
#include "pr/string_ops.h"

#include "dom/src/dom_agent.h"
#include "dom/src/dom_mutation.h"
#include "dom/src/dom_node.h"
#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// A document on an agent whose microtasks run when the test performs a checkpoint, as a browsing context's do.
struct Microtasks {
    PrDomAgent* agent = prDomAgentCreate(manualClock(), nullptr);
    DomDocumentHost host = {
        .context = this,
        .agent = agent,
        .fetch = [](void*, const DomFetchRequest*, DomFetchFn done, void* data, void (*)(void*)) {
            DomFetchResult result{.status = PrStatus_NotFound};
            done(data, &result);
        },
        .sheetsChanged = [](void*) {},
        .queueTask = [](void*, void (*)(void*), void*, void (*)(void*)) {},
        .queueDelayingTask = [](void*, void (*)(void*), void*, void (*)(void*)) {},
        .compile = [](void*, PrDomEventTarget*, PrDomElement*, PrDomEventHandler, PrStringView,
            PrDomEventHandlerCallback*) { return false; },
        .embedChanged = [](void*, PrDomElement*, PrStringView) {},
    };

    Microtasks() = default;
    ~Microtasks() { prDomAgentDestroy(agent); }
    Microtasks(const Microtasks&) = delete;
    Microtasks& operator=(const Microtasks&) = delete;

    uint32_t queued() const { return agent->microtasks.count - agent->microtasksHead; }
    void run() { prDomAgentPerformMicrotaskCheckpoint(agent); }
};

struct Delivered {
    int calls = 0;
    uint32_t records = 0;
};

PrDomMutationCallback callbackFor(Delivered* delivered) {
    return PrDomMutationCallback{
        [](void* context, PrDomMutationObserver* observer) {
            Delivered* seen = static_cast<Delivered*>(context);
            ++seen->calls;
            seen->records += prDomMutationObserverRecordCount(observer);
            PrDomMutationRecord* record = prDomMutationRecordCreate();
            while (prDomMutationObserverTakeRecord(observer, record)) {
            }
            prDomMutationRecordDestroy(record);
        },
        delivered,
        nullptr,
        nullptr,
        nullptr,
    };
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a mutation observer is told of the changes it observes in one microtask") {
    Microtasks microtasks;
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    document->host = &microtasks.host;
    document->clock = manualClock();
    PrDomElement* parent = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    domNodeRetain(parent);
    Delivered delivered;
    PrDomMutationCallback callback = callbackFor(&delivered);
    PrDomMutationObserver* observer = domMutationObserverCreate(&callback);
    PrDomMutationObserverInit nothing = prDomMutationObserverInitDefault();
    CHECK(domMutationObserverObserve(observer, parent, &nothing, nullptr, 0) == PrStatus_InvalidData);
    PrDomMutationObserverInit init = prDomMutationObserverInitDefault();
    init.childList = true;
    init.attributeOldValue = true;
    init.hasAttributeOldValue = true;
    REQUIRE(domMutationObserverObserve(observer, parent, &init, nullptr, 0) == PrStatus_Ok);

    domSetAttribute(parent, PrDomNamespace_None, "id", "a");
    domSetAttribute(parent, PrDomNamespace_None, "id", "b");
    REQUIRE(observer->records.count == 2);
    CHECK(prRawStringIsNull(&observer->records.data[0]->oldValue));
    CHECK(prRawStringView(&observer->records.data[1]->oldValue) == "a");
    CHECK(microtasks.queued() == 1);

    // Replacing every child produces one record of the nodes that it removed and added.
    domInsert(parent, domTextCreate(document, "x"), nullptr);
    domInsert(parent, domTextCreate(document, "y"), nullptr);
    domReplaceAll(parent, domTextCreate(document, "z"));
    REQUIRE(observer->records.count == 5);
    PrDomMutationRecord* all = observer->records.data[4];
    CHECK(all->type == PrDomMutationType_ChildList);
    CHECK(all->removed.count == 2);
    CHECK(all->added.count == 1);

    microtasks.run();
    CHECK(delivered.calls == 1);
    CHECK(delivered.records == 5);

    domMutationObserverDisconnect(observer);
    domSetAttribute(parent, PrDomNamespace_None, "id", "c");
    CHECK(observer->records.count == 0);
    domMutationObserverRelease(observer);
    domNodeRelease(parent);
    domNodeRelease(document);
}

TEST_CASE("an old value that is given observes the changes it applies to, even if it is false") {
    Microtasks microtasks;
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    document->host = &microtasks.host;
    PrDomElement* parent = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    domNodeRetain(parent);
    Delivered delivered;
    PrDomMutationCallback callback = callbackFor(&delivered);
    PrDomMutationObserver* observer = domMutationObserverCreate(&callback);
    // Not given, a false old value asks for nothing.
    PrDomMutationObserverInit absent = prDomMutationObserverInitDefault();
    CHECK(domMutationObserverObserve(observer, parent, &absent, nullptr, 0) == PrStatus_InvalidData);
    PrDomMutationObserverInit init = prDomMutationObserverInitDefault();
    init.hasAttributeOldValue = true;
    REQUIRE(domMutationObserverObserve(observer, parent, &init, nullptr, 0) == PrStatus_Ok);
    domSetAttribute(parent, PrDomNamespace_None, "id", "a");
    domSetAttribute(parent, PrDomNamespace_None, "id", "b");
    REQUIRE(observer->records.count == 2);
    CHECK(observer->records.data[0]->type == PrDomMutationType_Attributes);
    CHECK(prRawStringIsNull(&observer->records.data[1]->oldValue));
    microtasks.run();

    PrDomText* text = domTextCreate(document, "x");
    domInsert(parent, text, nullptr);
    PrDomMutationObserverInit data = prDomMutationObserverInitDefault();
    data.hasCharacterDataOldValue = true;
    REQUIRE(domMutationObserverObserve(observer, text, &data, nullptr, 0) == PrStatus_Ok);
    REQUIRE(domReplaceData(text, 0, 1, "y") == PrStatus_Ok);
    REQUIRE(observer->records.count == 1);
    CHECK(observer->records.data[0]->type == PrDomMutationType_CharacterData);
    CHECK(prRawStringIsNull(&observer->records.data[0]->oldValue));
    microtasks.run();

    domMutationObserverRelease(observer);
    domNodeRelease(parent);
    domNodeRelease(document);
}

TEST_CASE("replacing every child with one of them makes one record, and with another parent's child two") {
    Microtasks microtasks;
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    document->host = &microtasks.host;
    PrDomElement* parent = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    PrDomElement* other = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    domNodeRetain(parent);
    domNodeRetain(other);
    PrDomText* kept = domTextCreate(document, "b");
    domInsert(parent, domTextCreate(document, "a"), nullptr);
    domInsert(parent, kept, nullptr);
    domInsert(parent, domTextCreate(document, "c"), nullptr);
    PrDomText* moved = domTextCreate(document, "d");
    domInsert(other, moved, nullptr);
    Delivered delivered;
    PrDomMutationCallback callback = callbackFor(&delivered);
    PrDomMutationObserver* observer = domMutationObserverCreate(&callback);
    PrDomMutationObserverInit init = prDomMutationObserverInitDefault();
    init.childList = true;
    init.subtree = true;
    REQUIRE(domMutationObserverObserve(observer, document, &init, nullptr, 0) == PrStatus_Ok);
    domInsert(document, parent, nullptr);
    domInsert(parent, other, nullptr);
    microtasks.run();
    REQUIRE(observer->records.count == 0);

    // `other` sits after `c`; the children are a, b, c, other.
    domReplaceAll(parent, kept);
    REQUIRE(observer->records.count == 1);
    CHECK(observer->records.data[0]->removed.count == 4);
    REQUIRE(observer->records.data[0]->added.count == 1);
    CHECK(observer->records.data[0]->added.data[0] == kept);
    CHECK(domNodeParent(kept) == parent);
    microtasks.run();

    // A node of another parent leaves it first, with a record of its own.
    domInsert(parent, other, nullptr);
    microtasks.run();
    domReplaceAll(parent, moved);
    REQUIRE(observer->records.count == 2);
    CHECK(observer->records.data[0]->target == other);
    CHECK(observer->records.data[0]->removed.count == 1);
    CHECK(observer->records.data[1]->target == parent);
    CHECK(observer->records.data[1]->removed.count == 2);
    microtasks.run();

    domMutationObserverRelease(observer);
    domNodeRelease(other);
    domNodeRelease(parent);
    domNodeRelease(document);
}

TEST_CASE("a node that leaves an observed subtree stays observed until the observer is next notified") {
    Microtasks microtasks;
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    document->host = &microtasks.host;
    PrDomElement* parent = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    PrDomElement* child = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    PrDomElement* grandchild = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    domNodeRetain(parent);
    domNodeRetain(child);
    domNodeRetain(grandchild);
    domInsert(parent, child, nullptr);
    domInsert(child, grandchild, nullptr);
    Delivered delivered;
    PrDomMutationCallback callback = callbackFor(&delivered);
    PrDomMutationObserver* observer = domMutationObserverCreate(&callback);
    PrDomMutationObserverInit init = prDomMutationObserverInitDefault();
    init.attributes = true;
    init.hasAttributes = true;
    init.subtree = true;
    REQUIRE(domMutationObserverObserve(observer, parent, &init, nullptr, 0) == PrStatus_Ok);

    // Removed, the child's subtree is still seen.
    domRemove(child);
    domSetAttribute(grandchild, PrDomNamespace_None, "id", "a");
    REQUIRE(observer->records.count == 1);
    CHECK(observer->records.data[0]->target == grandchild);
    // Once the observer is notified it is not.
    microtasks.run();
    CHECK(delivered.records == 1);
    domSetAttribute(grandchild, PrDomNamespace_None, "id", "b");
    CHECK(observer->records.count == 0);

    // Observing the parent again drops what its registration gave the nodes that left.
    domInsert(parent, child, nullptr);
    domRemove(child);
    REQUIRE(domMutationObserverObserve(observer, parent, &init, nullptr, 0) == PrStatus_Ok);
    domSetAttribute(grandchild, PrDomNamespace_None, "id", "c");
    CHECK(observer->records.count == 0);
    microtasks.run();

    domMutationObserverRelease(observer);
    domNodeRelease(grandchild);
    domNodeRelease(child);
    domNodeRelease(parent);
    domNodeRelease(document);
}

TEST_CASE("transient registrations go at the next notification even without a record, once for each source") {
    Microtasks microtasks;
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    document->host = &microtasks.host;
    PrDomElement* a = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    PrDomElement* x = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    PrDomElement* y = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    domNodeRetain(a);
    domNodeRetain(x);
    domNodeRetain(y);
    domInsert(a, x, nullptr);
    domInsert(x, y, nullptr);
    Delivered delivered;
    PrDomMutationCallback callback = callbackFor(&delivered);
    PrDomMutationObserver* observer = domMutationObserverCreate(&callback);
    PrDomMutationObserverInit init = prDomMutationObserverInitDefault();
    init.attributes = true;
    init.hasAttributes = true;
    init.subtree = true;
    REQUIRE(domMutationObserverObserve(observer, a, &init, nullptr, 0) == PrStatus_Ok);

    // An observer of attributes alone gets no record of a removal, and its transient registrations still go.
    domRemove(x);
    CHECK(observer->records.count == 0);
    CHECK(observer->transients.count == 1);
    microtasks.run();
    CHECK(delivered.records == 0);
    CHECK(observer->transients.count == 0);

    // A node removed twice before the notification has one transient registration from the source.
    domInsert(a, x, nullptr);
    domRemove(x);
    domInsert(a, x, nullptr);
    domRemove(x);
    CHECK(observer->transients.count == 1);

    // A node that leaves a node with a transient registration takes its source, so observing the source again drops
    // both.
    domRemove(y);
    CHECK(observer->transients.count == 2);
    REQUIRE(domMutationObserverObserve(observer, a, &init, nullptr, 0) == PrStatus_Ok);
    CHECK(observer->transients.count == 0);
    domSetAttribute(y, PrDomNamespace_None, "id", "a");
    CHECK(observer->records.count == 0);
    microtasks.run();

    domMutationObserverRelease(observer);
    domNodeRelease(y);
    domNodeRelease(x);
    domNodeRelease(a);
    domNodeRelease(document);
}

TEST_CASE("a document with no agent gives a removed node no transient registration") {
    PrDomDocument* document = domDocumentCreate(DomDocumentKind_Html);
    REQUIRE(domDocumentAgent(document) == nullptr);
    PrDomElement* parent = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    PrDomElement* child = domElementCreate(document, PrDomNamespace_Html, PrDomTag_Div, PrStringView{});
    domNodeRetain(parent);
    domNodeRetain(child);
    domInsert(parent, child, nullptr);
    Delivered delivered;
    PrDomMutationCallback callback = callbackFor(&delivered);
    PrDomMutationObserver* observer = domMutationObserverCreate(&callback);
    PrDomMutationObserverInit init = prDomMutationObserverInitDefault();
    init.childList = true;
    init.subtree = true;
    REQUIRE(domMutationObserverObserve(observer, parent, &init, nullptr, 0) == PrStatus_Ok);
    domRemove(child);
    CHECK(observer->records.count == 1);
    CHECK(observer->transients.count == 0);
    domMutationObserverRelease(observer);
    domNodeRelease(child);
    domNodeRelease(parent);
    domNodeRelease(document);
}
