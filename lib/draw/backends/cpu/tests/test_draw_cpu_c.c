#include "pr/draw_cpu.h"

int prTestDrawCpuCApi(void);

// The CPU backend's header compiles as C.
int prTestDrawCpuCApi(void) {
    PrDrawCpuOptions options = {0};
    return options.pool != NULL;
}
