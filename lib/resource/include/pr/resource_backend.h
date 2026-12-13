// The interface that a program's resources implement.

#pragma once

#include "pr/base.h"
#include "pr/blob.h"
#include "pr/resource.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a program's resources, at the start of their state. Each implements the function of pr/resource.h
// that it is named for. A name that reaches openFn is confined (prFilePathIsConfined).
struct PrResources {
    void (*destroyFn)(PrResources* resources);
    const PrBlob* PR_NULLABLE (*PR_NONNULL openFn)(PrResources* resources, PrStringView name);
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
