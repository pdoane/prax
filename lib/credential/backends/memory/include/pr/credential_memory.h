// A store of secrets in the program's memory, for tests and for programs that keep nothing between runs.

#pragma once

#include "pr/base.h"
#include "pr/credential.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates an empty store in memory, which shares its secrets with no other store. They are freed when it is destroyed.
PrCredentialStore* prCredentialMemoryCreate(void);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
