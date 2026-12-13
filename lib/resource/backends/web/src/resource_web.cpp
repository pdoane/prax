// The resources of a program on the web.

#include "pr/resource_web.h"

#include "pr/raw_string.h"

#include "resource/backends/shared/src/resource_shared_directory.h"
#include "resource/backends/shared/src/resource_shared_posix.h"

#include <stdlib.h>
#include <string.h>

// The path of the script that Node.js runs, in memory from malloc, or null on a page (resource_web.js).
extern "C" char* PR_NULLABLE prResourceWebScript(void);

using namespace pr_impl;

PrResources* PR_NULLABLE prResourceWebCreate(void) {
    char* script = prResourceWebScript();
    PrRawString directory = prRawStringCopy("/resources");
    if (script != nullptr) {
        prRawStringReset(&directory);
        directory = resourceDirectoryBeside(PrStringView{script, strlen(script)});
        free(script);
    }
    return resourceDirectoryCreate(directory, resourcePosixOpen);
}
