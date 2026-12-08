#include "pr/app_host.h"

int prTestAppHostCApi(void);

// The public header compiled as C. Destroying nothing does nothing.
int prTestAppHostCApi(void) {
    prAppHostDestroy(NULL);
    return 0;
}
