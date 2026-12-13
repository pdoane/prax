// The memory secret store: secrets held in the program's memory.

#include "pr/credential_memory.h"

#include "pr/alloc.h"
#include "pr/credential_backend.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// An account's secret. The secret's bytes are in a buffer of their own, so that the entries moving, as the array of
// them grows or an entry is removed, moves only the buffer's address, and leaves no copy of the secret behind.
struct Entry {
    PrRawString account;
    PrTextBuffer secret;
};

struct MemoryStore : PrCredentialStore {
    RawArray<Entry> entries;
};

uint32_t find(const MemoryStore* store, PrStringView account) {
    for (uint32_t i = 0; i < store->entries.count; ++i) {
        if (prRawStringView(&store->entries.data[i].account) == account)
            return i;
    }
    return store->entries.count;
}

void destroyMemory(PrCredentialStore* base) {
    MemoryStore* store = static_cast<MemoryStore*>(base);
    for (Entry& entry : store->entries) {
        prRawStringReset(&entry.account);
        prTextBufferReset(&entry.secret);
    }
    store->entries.reset();
    prMemoryFree(store);
}

PrStatus readMemory(PrCredentialStore* base, PrStringView account, PrTextBuffer* out) {
    MemoryStore* store = static_cast<MemoryStore*>(base);
    uint32_t index = find(store, account);
    if (index == store->entries.count)
        return PrStatus_NotFound;
    prTextBufferAppend(out, prTextBufferView(&store->entries.data[index].secret));
    return PrStatus_Ok;
}

PrStatus writeMemory(PrCredentialStore* base, PrStringView account, PrStringView secret) {
    MemoryStore* store = static_cast<MemoryStore*>(base);
    uint32_t index = find(store, account);
    if (index == store->entries.count) {
        store->entries.push(Entry{.account = prRawStringCopy(account), .secret = {}});
        index = store->entries.count - 1;
    }
    PrTextBuffer* stored = &store->entries.data[index].secret;
    prTextBufferClear(stored);
    prTextBufferAppend(stored, secret);
    return PrStatus_Ok;
}

PrStatus removeMemory(PrCredentialStore* base, PrStringView account) {
    MemoryStore* store = static_cast<MemoryStore*>(base);
    uint32_t index = find(store, account);
    if (index == store->entries.count)
        return PrStatus_NotFound;
    prRawStringReset(&store->entries.data[index].account);
    prTextBufferReset(&store->entries.data[index].secret);
    store->entries.erase(index);
    return PrStatus_Ok;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrCredentialStore* prCredentialMemoryCreate(void) {
    MemoryStore* store = allocZeroed<MemoryStore>();
    store->destroyFn = destroyMemory;
    store->readFn = readMemory;
    store->writeFn = writeMemory;
    store->removeFn = removeMemory;
    return store;
}
