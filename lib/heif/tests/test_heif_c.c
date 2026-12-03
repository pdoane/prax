#include "pr/heif.h"

int prTestHeifCApi(void);

// The public header compiled as C. A file type of HEIF's brands is its signature, and a file of nothing else is
// invalid.
int prTestHeifCApi(void) {
    static const uint8_t file[] = {0, 0, 0, 16, 'f', 't', 'y', 'p', 'a', 'v', 'i', 'f', 0, 0, 0, 0};
    PrByteView bytes = {file, sizeof(file)};
    int result = prHeifSignatureBytes(bytes) != sizeof(file) || !prHeifHasSignature(bytes, NULL);
    const PrBlob* blob = prBlobCopy(bytes);
    PrHeif* heif = NULL;
    result |= prHeifCreate(blob, NULL, &heif) != PrStatus_InvalidData || heif != NULL;
    prBlobRelease(blob);
    PrHeifLimits limits = prHeifLimitsDefault();
    result |= limits.workingBytes == 0 || kPrHeifImageNone != 0xffffffffu;
    return result;
}
