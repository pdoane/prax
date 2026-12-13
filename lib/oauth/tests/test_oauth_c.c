#include "pr/oauth.h"

int prTestOauthCApi(void);

int prTestOauthCApi(void) {
    PrOauthProvider provider = {0};
    PrOauthEvent event = {0};
    return provider.clientId.size == 0 && event.kind == PrOauthEventKind_Code ? 0 : 1;
}
