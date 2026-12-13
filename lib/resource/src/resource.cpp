// Resources, through the table of the backend that made them.

#include "pr/resource.h"

#include "pr/file_path.h"
#include "pr/resource_backend.h"

void prResourcesDestroy(PrResources* PR_NULLABLE resources) {
    if (resources != nullptr)
        resources->destroyFn(resources);
}

const PrBlob* PR_NULLABLE prResourcesOpen(PrResources* resources, PrStringView name) {
    return prFilePathIsConfined(name) ? resources->openFn(resources, name) : nullptr;
}
