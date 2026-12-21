#include "pr/draw_gpu.h"

int prTestDrawGpuCApi(void);

// The public header compiles as C, with the options that a caller fills in.
int prTestDrawGpuCApi(void) {
    PrDrawGpuOptions options = {.reference = PrDrawGpuReferenceFlag_Order | PrDrawGpuReferenceFlag_NoCache};
    PrStatus (*create)(PrGpuDevice*, const PrDrawGpuOptions*, PrDrawExecutor**) = prDrawGpuCreate;
    return create == NULL || options.reference == 0;
}
