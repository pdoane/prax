// The rules for the request that an exchange is given (http_shared_request.h).

#include "http/backends/shared/src/http_shared_request.h"

#include "pr/ascii.h"

namespace pr_impl {

namespace {

bool isFieldValue(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (text.data[i] == '\r' || text.data[i] == '\n' || text.data[i] == 0)
            return false;
    }
    return true;
}

PrStatus check(const PrHttpRequestDesc* desc, const PrUrl* url) {
    PrStringView scheme = prUrlScheme(url);
    if (scheme != "https" && scheme != "http")
        return PrStatus_NotSupported;
    if (prUrlHost(url).size == 0 || !httpSharedIsToken(httpSharedRequestMethod(desc)))
        return PrStatus_InvalidData;
    for (uint32_t i = 0; i < desc->headerCount; ++i) {
        if (!httpSharedIsToken(desc->headers[i].name) || !isFieldValue(desc->headers[i].value))
            return PrStatus_InvalidData;
    }
    return PrStatus_Ok;
}

} // namespace

PrStatus httpSharedRequestCheck(const PrHttpRequestDesc* desc, PrUrl* PR_NULLABLE* PR_NONNULL url) {
    *url = nullptr;
    PrUrl* parsed = nullptr;
    if (prUrlCreate(desc->url, nullptr, PrCharset_Utf8, &parsed) != PrStatus_Ok)
        return PrStatus_InvalidData;
    PrStatus status = check(desc, parsed);
    if (status != PrStatus_Ok) {
        prUrlDestroy(parsed);
        return status;
    }
    *url = parsed;
    return PrStatus_Ok;
}

PrStringView httpSharedRequestMethod(const PrHttpRequestDesc* desc) {
    return desc->method.data != nullptr ? desc->method : PrStringView{"GET"};
}

uint16_t httpSharedUrlPort(const PrUrl* url) {
    int32_t port = prUrlPort(url);
    return uint16_t(port >= 0 ? port : prUrlScheme(url) == "https" ? 443 : 80);
}

bool httpSharedFieldIsFraming(PrStringView name) {
    return prAsciiEqualsFold(name, "host") || prAsciiEqualsFold(name, "content-length") ||
        prAsciiEqualsFold(name, "transfer-encoding") || prAsciiEqualsFold(name, "connection");
}

bool httpSharedIsToken(PrStringView text) {
    if (text.size == 0)
        return false;
    for (size_t i = 0; i < text.size; ++i) {
        if (!prAsciiIsHttpToken(text.data[i]))
            return false;
    }
    return true;
}

} // namespace pr_impl
