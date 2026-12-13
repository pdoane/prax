#include "pr/imap.h"
#include "pr/imap_response.h"

int prTestImapCApi(void);

// The public headers compiled as C.
int prTestImapCApi(void) {
    PrStringView set = PR_SV("1:3,7");
    uint32_t first = 0;
    uint32_t last = 0;
    int result = !prImapSetNext(&set, &first, &last) || first != 1 || last != 3;
    PrDateTime date;
    result |= !prImapDateTimeParse(PR_SV("17-Jul-1996 02:44:25 -0700"), &date);
    return result;
}
