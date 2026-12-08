#include "pr/command.h"

int prTestCommandCApi(void);

// The public header compiled as C. A palette's query matches, and destroying nothing does nothing.
int prTestCommandCApi(void) {
    int result = !prCommandMatches(PR_SV("open"), PR_SV("Open File"), PR_SV(""));
    prCommandRegistryDestroy(NULL);
    return result;
}
