// What the backends of resources share where a platform keeps them as the files of a directory.

#include "resource/backends/shared/src/resource_shared_directory.h"

#include "pr/file_path.h"
#include "pr/memory.h"
#include "pr/resource_backend.h"
#include "pr/text_buffer.h"

namespace pr_impl {

namespace {

// Resources that are the files under a directory.
struct DirectoryResources : PrResources {
    PrRawString directory;
    ResourceFileOpenFn openFile;
};

void destroy(PrResources* resources) {
    prRawStringReset(&static_cast<DirectoryResources*>(resources)->directory);
    prMemoryFree(resources);
}

const PrBlob* PR_NULLABLE openResource(PrResources* resources, PrStringView name) {
    DirectoryResources* directory = static_cast<DirectoryResources*>(resources);
    PrTextBuffer path{};
    prTextBufferAppend(&path, prRawStringView(&directory->directory));
    prFilePathAppend(&path, name);
    const PrBlob* blob = directory->openFile(prTextBufferView(&path));
    prTextBufferReset(&path);
    return blob;
}

} // namespace

PrRawString resourceDirectoryBeside(PrStringView executable) {
    if (executable.isEmpty())
        return prRawStringNull();
    PrStringView name = prFilePathName(executable);
    PrStringView extension = prFilePathExtension(name);
    PrTextBuffer directory{};
    prTextBufferAppend(&directory, prFilePathParent(executable));
    prFilePathAppend(&directory, PrStringView{name.data, name.size - extension.size});
    prTextBufferAppend(&directory, ".resources");
    return prTextBufferTake(&directory);
}

PrResources* resourceDirectoryCreate(PrRawString directory, ResourceFileOpenFn open) {
    DirectoryResources* resources = static_cast<DirectoryResources*>(prMemoryAllocZeroed(sizeof(DirectoryResources)));
    resources->destroyFn = destroy;
    resources->openFn = openResource;
    resources->directory = directory;
    resources->openFile = open;
    return resources;
}

} // namespace pr_impl
