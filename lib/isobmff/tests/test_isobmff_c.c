#include "pr/isobmff.h"

int prTestIsobmffCApi(void);

// The public header compiled as C. A free box is read from its header, and walked as the one box of its span.
int prTestIsobmffCApi(void) {
    static const uint8_t bytes[] = {0, 0, 0, 10, 'f', 'r', 'e', 'e', 1, 2};
    PrByteView view = {bytes, sizeof(bytes)};
    PrIsobmffBoxHeader header;
    int result = prIsobmffBoxHeaderRead(view, &header) != PrStatus_Ok;
    result |= header.type != PR_ISOBMFF_TYPE("free") || header.size != 10;
    PrIsobmffBoxReader reader = prIsobmffBoxReaderCreate(view);
    PrIsobmffBox box;
    result |= !prIsobmffBoxReaderNext(&reader, &box) || box.payload.size != 2;
    result |= prIsobmffBoxReaderNext(&reader, &box) || reader.invalid;
    PrIsobmffLimits limits = prIsobmffLimitsDefault();
    result |= limits.workingBytes == 0;
    return result;
}
