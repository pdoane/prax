#include "pr/file.h"
#include "pr/file_select.h"
#if defined(_WIN32)
#include "pr/file_windows.h"
#else
#include "pr/file_posix.h"
#endif

int prTestFileCApi(void);

// The public headers compiled as C. Destroying no file system, handle or watch does nothing.
int prTestFileCApi(void) {
    prFileSystemDestroy(NULL);
    prFileHandleClose(NULL);
    prFileWatchDestroy(NULL);
#if defined(_WIN32)
    PrFileSystem* fs = prFileWindowsCreate();
#else
    PrFileSystem* fs = prFilePosixCreate();
#endif
    PrFileInfo info;
    bool missing = !prFileInfo(fs, PR_SV("no such file"), &info) && info.kind == PrFileKind_None;
    prFileSystemDestroy(fs);
    return missing ? 0 : 1;
}
