#include "pr/draw_writer_svg.h"

int prTestDrawWriterSvgCApi(void);

static void discard(void* context, uint32_t output, PrByteView bytes) {
    (void)context;
    (void)output;
    (void)bytes;
}

// Tests that the public header compiles as C. An empty document is written.
int prTestDrawWriterSvgCApi(void) {
    PrDrawWriter* writer = prDrawWriterSvgCreate(NULL);
    PrDrawWriterDocumentDesc desc = {.write = discard};
    prDrawWriterWrite(writer, &desc, NULL, 0);
    prDrawWriterDestroy(writer);
    return 0;
}
