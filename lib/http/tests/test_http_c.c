#include "pr/http_builtin.h"
#include "pr/http_server.h"

int prTestHttpCApi(void);

// The public headers compiled as C. Destroying nothing does nothing.
int prTestHttpCApi(void) {
    prHttpDestroy(NULL);
    prHttpExchangeDestroy(NULL);
    prHttpServerDestroy(NULL);
    return 0;
}
