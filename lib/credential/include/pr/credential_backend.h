// The interface that credential backends implement. Callers use the functions of pr/credential.h, which call these.
// Only backends include this header.

#pragma once

#include "pr/base.h"
#include "pr/credential.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a store's backend, at the start of its state. Each implements the function of pr/credential.h that
// it is named for.
struct PrCredentialStore {
    void (*destroyFn)(PrCredentialStore* store);
    PrStatus (*readFn)(PrCredentialStore* store, PrStringView account, PrTextBuffer* out);
    PrStatus (*writeFn)(PrCredentialStore* store, PrStringView account, PrStringView secret);
    PrStatus (*removeFn)(PrCredentialStore* store, PrStringView account);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
