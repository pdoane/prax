#include "pr/fetch_api.h"

int prTestFetchApiCApi(void);

// The public header compiled as C. A request made from a URL alone is a GET with default members.
int prTestFetchApiCApi(void) {
    PrFetchRequestInit init = {0};
    PrFetchRequest* request = NULL;
    PrStringView error = {0};
    if (prFetchRequestCreate(NULL, PR_SV("https://example.org/"), (PrStringView){0}, &init, &request, &error) !=
            PrStatus_Ok)
        return 1;
    int result = prFetchRequestMethod(request).size != 3 || prFetchRequestKeepalive(request);
    PrFetchHeaders* headers = prFetchRequestHeaders(request);
    result |= prFetchHeadersAppend(headers, PR_SV("x"), PR_SV("1")) != PrStatus_Ok;
    prFetchRequestRelease(request);
    prFetchHeadersRelease(NULL);
    prFetchResponseRelease(NULL);
    return result;
}
