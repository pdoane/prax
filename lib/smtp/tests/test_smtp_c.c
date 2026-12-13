#include "pr/smtp.h"

int prTestSmtpCApi(void);

// The public header compiled as C.
int prTestSmtpCApi(void) {
    PrSmtpReply reply = {250, 2, 0, 0, PR_SV("ok")};
    PrSmtpEvent event = {PrSmtpEventKind_Done, 1, reply, PR_SV(""), PrNetError_None};
    return event.reply.code != 250;
}
