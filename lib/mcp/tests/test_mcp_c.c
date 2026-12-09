#include "pr/mcp.h"
#include "pr/mcp_http.h"

int prTestMcpCApi(void);

// The public headers compiled as C. Destroying nothing does nothing.
int prTestMcpCApi(void) {
    prMcpServerDestroy(NULL);
    prMcpHttpDestroy(NULL);
    return 0;
}
