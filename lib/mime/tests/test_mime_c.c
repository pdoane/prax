#include "pr/mime.h"
#include "pr/mime_format.h"
#include "pr/mime_header.h"
#include "pr/mime_message.h"
#include "pr/mime_sniff.h"
#include "pr/mime_transfer.h"

int prTestMimeCApi(void);

// The public headers compiled as C.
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
    result |= prMimeTransferEncodingFromName(PR_SV("Base64")) != PrMimeTransferEncoding_Base64;
    PrMimeAddressList* addresses = prMimeAddressListCreate(PR_SV("A <a@example.com>, b@example.com"));
    result |= prMimeAddressListCount(addresses) != 2;
    prMimeAddressListDestroy(addresses);
    PrMimeMessage* message = prMimeMessageCreate(PR_SV("Subject: hi\r\n\r\nbody\r\n"));
    result |= prMimeMessagePartCount(message) != 1;
    result |= prMimeMessageFindText(message, PR_SV("text/plain")) != 0;
    prMimeMessageDestroy(message);
    return result;
}
