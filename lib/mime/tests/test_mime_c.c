#include "pr/mime.h"
#include "pr/mime_format.h"
#include "pr/mime_sniff.h"

int prTestMimeCApi(void);

// The public header compiled as C.
int prTestMimeCApi(void) {
    int result = prMimeTypeEssenceFromString(PR_SV("text/html; charset=utf-8")).size != 9;
    PrMimeType* type = NULL;
    PrStringView value = {NULL, 0};
    result |= !prMimeTypeCreate(PR_SV("text/html;charset=utf-8"), &type);
    result |= !prMimeTypeParameter(type, PR_SV("charset"), &value);
    prMimeTypeDestroy(type);
    result |= !prMimeTypeIsJavaScript(PR_SV("text/javascript"));
    result |= !prMimeTypeIsXml(PR_SV("image/svg+xml"));
    const uint8_t png[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    PrByteView bytes = {png, sizeof(png)};
    result |= prMimeFormatFromBytes(bytes, PR_SV("")) != PrMimeFormat_Png;
    result |= prMimeFormatInfo(PrMimeFormat_Png).kind != PrMimeFormatKind_Image;
    PrMimeSniffResource resource = {PR_SV("image/jpeg"), PrMimeSniffFlag_NoSniff};
    result |= prMimeSniffNeedsHeader(&resource);
    return result;
}
