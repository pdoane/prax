#include "dom/src/dom_mutation.h"

#include "pr/alloc.h"
#include "pr/hash.h"
#include "pr/string_array.h"
#include "pr/string_ops.h"

#include "dom/src/dom_agent.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_slot.h"

namespace pr_impl {
namespace {

void resetRegistration(DomObserverRegistration* registration) {
    stringsReset(&registration->attributeFilter);
    domNodeRelease(registration->node);
}

uint32_t transientHash(const PrDomNode* node, const PrDomNode* source) {
    return uint32_t(prHashMixKeys(uint64_t(uintptr_t(node)), uint64_t(uintptr_t(source))));
}

// Returns true if the observer has a transient registration on `node` that comes from its registration on `source`.
bool hasTransient(const PrDomMutationObserver* observer, const PrDomNode* node, const PrDomNode* source) {
    return observer->transientIndex.find(transientHash(node, source), [&](uint32_t at) {
        return observer->transients.data[at].node == node && observer->transients.data[at].source == source;
    }) != kHashMissing;
}

// Removes the observer's transient registrations: all of them if `source` is null, and otherwise those that come from
// its registration on `source`.
void dropTransients(PrDomMutationObserver* observer, const PrDomNode* PR_NULLABLE source) {
    if (observer->transients.count == 0)
        return;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < observer->transients.count; ++i) {
        DomTransientRegistration transient = observer->transients.data[i];
        if (source == nullptr || transient.source == source)
            domNodeRelease(transient.node);
        else
            observer->transients.data[kept++] = transient;
    }
    observer->transients.resize(kept);
    observer->transientIndex.clear();
    for (uint32_t i = 0; i < kept; ++i)
        observer->transientIndex.insert(transientHash(observer->transients.data[i].node,
            observer->transients.data[i].source), i);
}

// Returns the observer's registration on `node`, or null if it has none.
DomObserverRegistration* PR_NULLABLE registrationOn(PrDomMutationObserver* observer, const PrDomNode* node) {
    for (uint32_t i = 0; i < observer->registrations.count; ++i) {
        if (observer->registrations.data[i].node == node)
            return &observer->registrations.data[i];
    }
    return nullptr;
}

DomMutationObservers* observersOf(PrDomDocument* document) {
    if (document->observers == nullptr)
        document->observers = allocZeroed<DomMutationObservers>();
    return document->observers;
}

// Adds the observer to the document's list, if it is not on it yet.
void list(PrDomMutationObserver* observer, PrDomDocument* document) {
    if (observer->documents.find(document) != kArrayMissing)
        return;
    domDocumentRetain(document);
    observer->documents.push(document);
    observersOf(document)->observers.push(observer);
}

// Removes the observer from every list that it is on, and drops its registrations and records. Then releases the
// documents, which may destroy them.
void clear(PrDomMutationObserver* observer) {
    for (uint32_t i = 0; i < observer->documents.count; ++i)
        observer->documents.data[i]->observers->observers.removeFirst(observer);
    for (uint32_t i = 0; i < observer->registrations.count; ++i)
        resetRegistration(&observer->registrations.data[i]);
    observer->registrations.clear();
    dropTransients(observer, nullptr);
    for (uint32_t i = 0; i < observer->records.count; ++i)
        domMutationRecordDestroy(observer->records.data[i]);
    observer->records.clear();
    RawArray<PrDomDocument* PR_NONNULL> documents = observer->documents;
    observer->documents = {};
    for (uint32_t i = 0; i < documents.count; ++i)
        domDocumentRelease(documents.data[i]);
    documents.reset();
}

// dom/#notify-mutation-observers, for one observer: passes its records to its callback, which takes them. Then the
// slots of its documents fire, as dom/#notify-mutation-observers requires.
void notify(void* data) {
    PrDomMutationObserver* observer = static_cast<PrDomMutationObserver*>(data);
    observer->pending = false;
    dropTransients(observer, nullptr);
    if (observer->records.count != 0)
        observer->callback.invoke(observer->callback.context, reinterpret_cast<PrDomMutationObserver*>(observer));
    for (uint32_t i = 0; i < observer->documents.count; ++i)
        domSlotsFire(observer->documents.data[i]);
    if (observer->callback.pending != nullptr)
        observer->callback.pending(observer->callback.context, reinterpret_cast<PrDomMutationObserver*>(observer), false);
    domMutationObserverRelease(observer);
}

// The notification of an observer whose microtask never runs, which leaves its records with it.
void notifyDropped(void* data) {
    PrDomMutationObserver* observer = static_cast<PrDomMutationObserver*>(data);
    observer->pending = false;
    dropTransients(observer, nullptr);
    if (observer->callback.pending != nullptr)
        observer->callback.pending(observer->callback.context, reinterpret_cast<PrDomMutationObserver*>(observer), false);
    domMutationObserverRelease(observer);
}

// dom/#queue-a-mutation-observer-compound-microtask, for the observer: queues its notification in the agent of
// `document`, unless one is queued already.
void schedule(PrDomMutationObserver* observer, PrDomDocument* document) {
    PrDomAgent* agent = domDocumentAgent(document);
    if (observer->pending || agent == nullptr)
        return;
    domAgentQueueMicrotask(agent, notify, notifyDropped, observer);
    observer->pending = true;
    domMutationObserverRetain(observer);
    if (observer->callback.pending != nullptr)
        observer->callback.pending(observer->callback.context, reinterpret_cast<PrDomMutationObserver*>(observer), true);
}

// An observer that is interested in a record, and whether the record takes the old value
// (dom/#queue-a-mutation-record).
struct Interested {
    PrDomMutationObserver* observer;
    bool oldValue;
};

PrDomNode* PR_NULLABLE retained(PrDomNode* PR_NULLABLE node) {
    if (node != nullptr)
        domNodeRetain(node);
    return node;
}

void queueRecord(PrDomNode* target, PrDomMutationType type, PrStringView name, PrStringView space,
        PrStringView oldValue, PrDomNode* const PR_NONNULL* PR_NULLABLE added,
        uint32_t addedCount, PrDomNode* const PR_NONNULL* PR_NULLABLE removed,
        uint32_t removedCount, PrDomNode* PR_NULLABLE previous, PrDomNode* PR_NULLABLE next) {
    PrDomDocument* document = target->document;
    DomMutationObservers* observers = document->observers;
    if (observers == nullptr || observers->suppressed != 0)
        return;
    RawArray<Interested> interested;
    for (PrDomNode* node = target; node != nullptr; node = domNodeParent(node)) {
        for (uint32_t k = 0; k < observers->observers.count; ++k) {
            PrDomMutationObserver* observer = observers->observers.data[k];
            for (uint32_t r = 0; r < observer->registrations.count; ++r) {
                // The registration applies on its own node, and through a transient registration on `node` that comes
                // from it.
                const DomObserverRegistration* registration = &observer->registrations.data[r];
                const PrDomMutationObserverInit& options = registration->options;
                bool own = registration->node == node;
                if (!own && (!options.subtree || observer->transients.count == 0 ||
                        !hasTransient(observer, node, registration->node)))
                    continue;
                if (node != target && !options.subtree)
                    continue;
                if (type == PrDomMutationType_Attributes) {
                    if (!options.attributes)
                        continue;
                    bool filtered = registration->attributeFilter.count != 0 || options.hasAttributeFilter;
                    bool listed = false;
                    for (uint32_t j = 0; j < registration->attributeFilter.count; ++j)
                        listed |= prRawStringView(&registration->attributeFilter.data[j]) == name;
                    if (filtered && (!listed || space.size != 0))
                        continue;
                }
                if ((type == PrDomMutationType_CharacterData && !options.characterData) ||
                        (type == PrDomMutationType_ChildList && !options.childList))
                    continue;
                bool old = (type == PrDomMutationType_Attributes && options.attributeOldValue) ||
                    (type == PrDomMutationType_CharacterData && options.characterDataOldValue);
                uint32_t at = 0;
                while (at < interested.count && interested.data[at].observer != observer)
                    ++at;
                if (at == interested.count)
                    interested.push(Interested{observer, old});
                else
                    interested.data[at].oldValue |= old;
            }
        }
    }
    for (uint32_t i = 0; i < interested.count; ++i) {
        PrDomMutationObserver* observer = interested.data[i].observer;
        PrDomMutationRecord* record = allocZeroed<PrDomMutationRecord>();
        record->type = type;
        record->target = retained(target);
        for (uint32_t j = 0; j < addedCount; ++j)
            record->added.push(retained(added[j]));
        for (uint32_t j = 0; j < removedCount; ++j)
            record->removed.push(retained(removed[j]));
        record->previous = retained(previous);
        record->next = retained(next);
        record->attributeName = prRawStringCopy(name);
        record->attributeNamespace = space.size != 0 ? prRawStringCopy(space) : prRawStringNull();
        record->oldValue = interested.data[i].oldValue ? prRawStringCopy(oldValue) : prRawStringNull();
        observer->records.push(record);
        schedule(observer, document);
    }
    interested.reset();
}

} // namespace

PrDomMutationObserver* domMutationObserverCreate(const PrDomMutationCallback* callback) {
    PrDomMutationObserver* observer = allocZeroed<PrDomMutationObserver>();
    observer->callback = *callback;
    if (callback->retain != nullptr)
        callback->retain(callback->context);
    observer->references = 1;
    return observer;
}

void domMutationObserverRetain(PrDomMutationObserver* observer) {
    ++observer->references;
}

void domMutationObserverRelease(PrDomMutationObserver* PR_NULLABLE observer) {
    if (observer == nullptr || --observer->references != 0)
        return;
    clear(observer);
    observer->registrations.reset();
    observer->transients.reset();
    observer->transientIndex.reset();
    observer->records.reset();
    if (observer->callback.release != nullptr)
        observer->callback.release(observer->callback.context);
    prMemoryFree(observer);
}

PrStatus domMutationObserverObserve(PrDomMutationObserver* observer, PrDomNode* target,
        const PrDomMutationObserverInit* options, const PrStringView* PR_NULLABLE filter, uint32_t filterCount) {
    // dom/#dom-mutationobserver-observe: an old value or a filter that is given, whatever its value, implies the kind
    // of change that it applies to. A true old value is given.
    PrDomMutationObserverInit effective = *options;
    if (!effective.hasAttributes &&
            (effective.hasAttributeOldValue || effective.attributeOldValue || effective.hasAttributeFilter))
        effective.attributes = true;
    if (!effective.hasCharacterData && (effective.hasCharacterDataOldValue || effective.characterDataOldValue))
        effective.characterData = true;
    if ((!effective.childList && !effective.attributes && !effective.characterData) ||
            (effective.attributeOldValue && !effective.attributes) ||
            (effective.hasAttributeFilter && !effective.attributes) ||
            (effective.characterDataOldValue && !effective.characterData))
        return PrStatus_InvalidData;
    if (DomObserverRegistration* registration = registrationOn(observer, target)) {
        // dom/#dom-mutationobserver-observe: the transient registrations that come from it go.
        dropTransients(observer, target);
        stringsClear(&registration->attributeFilter);
        for (uint32_t j = 0; j < filterCount; ++j)
            registration->attributeFilter.push(prRawStringCopy(filter[j]));
        registration->options = effective;
        return PrStatus_Ok;
    }
    DomObserverRegistration registration = {target, effective, {}};
    for (uint32_t j = 0; j < filterCount; ++j)
        registration.attributeFilter.push(prRawStringCopy(filter[j]));
    domNodeRetain(target);
    observer->registrations.push(registration);
    list(observer, target->document);
    return PrStatus_Ok;
}

void domMutationObserverDisconnect(PrDomMutationObserver* observer) {
    domMutationObserverRetain(observer);
    clear(observer);
    domMutationObserverRelease(observer);
}

bool domMutationObserverTake(PrDomMutationObserver* observer, PrDomMutationRecord* record) {
    if (observer->records.count == 0)
        return false;
    // The queued record gives its contents to `record`, and takes what `record` held with it when it is destroyed.
    PrDomMutationRecord* queued = observer->records.data[0];
    observer->records.erase(0, 1);
    DomMutationRecord held = *record;
    *static_cast<DomMutationRecord*>(record) = *queued;
    *static_cast<DomMutationRecord*>(queued) = held;
    domMutationRecordDestroy(queued);
    return true;
}

void domMutationRecordDestroy(PrDomMutationRecord* PR_NULLABLE record) {
    if (record == nullptr)
        return;
    domNodeRelease(record->target);
    for (uint32_t i = 0; i < record->added.count; ++i)
        domNodeRelease(record->added.data[i]);
    for (uint32_t i = 0; i < record->removed.count; ++i)
        domNodeRelease(record->removed.data[i]);
    domNodeRelease(record->previous);
    domNodeRelease(record->next);
    record->added.reset();
    record->removed.reset();
    prRawStringReset(&record->attributeName);
    prRawStringReset(&record->attributeNamespace);
    prRawStringReset(&record->oldValue);
    prMemoryFree(record);
}

void domMutationObserversDeliver(PrDomDocument* document) {
    DomMutationObservers* observers = document->observers;
    if (observers == nullptr)
        return;
    // dom/#notify-mutation-observers: every observer's transient registrations go, whether or not it has records.
    RawArray<PrDomMutationObserver* PR_NONNULL> delivering;
    for (uint32_t i = 0; i < observers->observers.count; ++i) {
        PrDomMutationObserver* observer = observers->observers.data[i];
        dropTransients(observer, nullptr);
        if (observer->records.count != 0) {
            domMutationObserverRetain(observer);
            delivering.push(observer);
        }
    }
    for (uint32_t i = 0; i < delivering.count; ++i) {
        PrDomMutationObserver* observer = delivering.data[i];
        if (observer->records.count != 0)
            observer->callback.invoke(observer->callback.context, reinterpret_cast<PrDomMutationObserver*>(observer));
        domMutationObserverRelease(observer);
    }
    delivering.reset();
}

void domMutationObserversDestroy(PrDomDocument* document) {
    DomMutationObservers* observers = document->observers;
    if (observers == nullptr)
        return;
    PR_ASSERT(observers->observers.count == 0);
    observers->observers.reset();
    prMemoryFree(observers);
    document->observers = nullptr;
}

void domMutationObserversAdopted(PrDomDocument* from, PrDomDocument* to) {
    if (from->observers == nullptr)
        return;
    for (uint32_t i = 0; i < from->observers->observers.count; ++i) {
        PrDomMutationObserver* observer = from->observers->observers.data[i];
        bool reaches = false;
        for (uint32_t j = 0; j < observer->registrations.count; ++j)
            reaches |= observer->registrations.data[j].node->document == to;
        for (uint32_t j = 0; j < observer->transients.count; ++j)
            reaches |= observer->transients.data[j].node->document == to;
        if (reaches)
            list(observer, to);
    }
}

void domQueueAttributeRecord(PrDomNode* target, PrStringView name, PrStringView space, PrStringView oldValue) {
    queueRecord(target, PrDomMutationType_Attributes, name, space, oldValue, nullptr, 0, nullptr, 0, nullptr, nullptr);
}

void domQueueCharacterDataRecord(PrDomNode* target, PrStringView oldValue) {
    queueRecord(target, PrDomMutationType_CharacterData, PrStringView{}, PrStringView{}, oldValue,
        nullptr, 0, nullptr, 0, nullptr, nullptr);
}

void domQueueTreeRecord(PrDomNode* target, PrDomNode* const PR_NONNULL* PR_NULLABLE added,
        uint32_t addedCount, PrDomNode* const PR_NONNULL* PR_NULLABLE removed,
        uint32_t removedCount, PrDomNode* PR_NULLABLE previous, PrDomNode* PR_NULLABLE next) {
    if (addedCount == 0 && removedCount == 0)
        return;
    queueRecord(target, PrDomMutationType_ChildList, PrStringView{}, PrStringView{}, PrStringView{},
        added, addedCount, removed, removedCount, previous, next);
}

void domMutationNodeRemoved(PrDomNode* parent, PrDomNode* node) {
    // Without an agent no notification would ever drop a transient registration, so none is added.
    DomMutationObservers* observers = parent->document->observers;
    if (observers == nullptr || domDocumentAgent(parent->document) == nullptr)
        return;
    for (uint32_t k = 0; k < observers->observers.count; ++k) {
        PrDomMutationObserver* observer = observers->observers.data[k];
        bool transients = observer->transients.count != 0;
        bool added = false;
        for (uint32_t r = 0; r < observer->registrations.count; ++r) {
            // dom/#concept-node-remove: a transient registration takes its source from the registration on the
            // ancestor, or from the one that a transient registration there comes from.
            PrDomNode* source = observer->registrations.data[r].node;
            if (!observer->registrations.data[r].options.subtree || (transients && hasTransient(observer, node, source)))
                continue;
            PrDomNode* ancestor = parent;
            while (ancestor != nullptr && ancestor != source && !(transients && hasTransient(observer, ancestor, source)))
                ancestor = domNodeParent(ancestor);
            if (ancestor == nullptr)
                continue;
            domNodeRetain(node);
            observer->transientIndex.insert(transientHash(node, source), observer->transients.count);
            observer->transients.push(DomTransientRegistration{node, source});
            added = true;
        }
        // The notification drops the transient registrations, even if no record is queued for the observer.
        if (added)
            schedule(observer, parent->document);
    }
}

bool domMutationsSuppressed(const PrDomDocument* document) {
    return document->observers != nullptr && document->observers->suppressed != 0;
}

void domSuppressMutations(PrDomDocument* document, bool suppress) {
    DomMutationObservers* observers = observersOf(document);
    if (suppress)
        ++observers->suppressed;
    else
        --observers->suppressed;
}

} // namespace pr_impl
