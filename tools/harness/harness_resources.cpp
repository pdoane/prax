// The resources of the tests and the tools.

#include "tools/harness/harness_resources.h"

#include "pr/assert.h"
#include "pr/resource_select.h"

namespace harness {

PrResources* programResources() {
    static PrResources* const resources = prResourcesCreate(PrResourceBackend_Default);
    if (resources == nullptr)
        PR_FATAL("the build has no resources");
    return resources;
}

} // namespace harness
