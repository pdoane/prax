// Credentials: secrets stored per account, in the platform's store or in memory.

#include "pr/credential.h"

#include "pr/credential_backend.h"

void prCredentialStoreDestroy(PrCredentialStore* PR_NULLABLE store) {
    if (store != nullptr)
        store->destroyFn(store);
}

PrStatus prCredentialStoreRead(PrCredentialStore* store, PrStringView account, PrTextBuffer* out) {
    return store->readFn(store, account, out);
}

PrStatus prCredentialStoreWrite(PrCredentialStore* store, PrStringView account, PrStringView secret) {
    return store->writeFn(store, account, secret);
}

PrStatus prCredentialStoreRemove(PrCredentialStore* store, PrStringView account) {
    return store->removeFn(store, account);
}
