#include "pr/draw_canvas.h"

int prTestDrawCanvasCApi(void);

// The Canvas 2D backend's header compiles as C.
int prTestDrawCanvasCApi(void) {
    PrDrawExecutor* executor = NULL;
    return executor != NULL;
}
