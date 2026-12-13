#include "pr/sasl.h"

int prTestSaslCApi(void);

// The public header compiled as C.
int prTestSaslCApi(void) {
    PrSaslClientDesc desc = {PrSaslMechanism_Plain, PR_SV("user"), PR_SV("pass"), PR_SV(""), PR_SV("")};
    PrSaslClient* client = prSaslClientCreate(&desc);
    PrTextBuffer out = {NULL, 0, 0};
    prSaslClientStart(client, &out);
    int result = out.size != 10;
    result |= prSaslClientFinish(client, PR_SV("")) != PrStatus_Ok;
    prTextBufferReset(&out);
    prSaslClientDestroy(client);
    return result;
}
