#include "pr/credential.h"
#include "pr/credential_memory.h"

int prTestCredentialCApi(void);

// The public headers compiled as C.
int prTestCredentialCApi(void) {
    PrCredentialStore* store = prCredentialMemoryCreate();
    int result = prCredentialStoreWrite(store, PR_SV("account"), PR_SV("secret")) != PrStatus_Ok;
    PrTextBuffer secret = {NULL, 0, 0};
    result |= prCredentialStoreRead(store, PR_SV("account"), &secret) != PrStatus_Ok;
    result |= secret.size != 6;
    prTextBufferReset(&secret);
    result |= prCredentialStoreRemove(store, PR_SV("account")) != PrStatus_Ok;
    prCredentialStoreDestroy(store);
    return result;
}
