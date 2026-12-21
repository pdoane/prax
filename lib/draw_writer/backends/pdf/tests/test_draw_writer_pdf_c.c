#include "pr/draw_writer_pdf.h"

int prTestDrawWriterPdfCApi(void);

static void discard(void* context, uint32_t output, PrByteView bytes) {
    (void)context;
    (void)output;
    (void)bytes;
}

// Tests that the public header compiles as C. An empty document is written.
int prTestDrawWriterPdfCApi(void) {
    PrDrawWriter* writer = prDrawWriterPdfCreate(NULL);
    PrDrawWriterDocumentDesc desc = {.write = discard};
    prDrawWriterWrite(writer, &desc, NULL, 0);
    prDrawWriterDestroy(writer);
    return 0;
}
