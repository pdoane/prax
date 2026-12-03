// What the fetcher backends share: the header lists that a fetch owns, and the checks of main fetch that every backend
// applies to a response before it delivers the response.

#include "fetch/backends/shared/src/fetch_shared.h"

#include "pr/ascii.h"
#include "pr/mime.h"

namespace pr_impl {

namespace {

// Returns true if the final response's MIME type does not block it (fetch/#main-fetch).
bool passesMimeTypeChecks(const FetchResponseCheck& check) {
    if (check.destination != PrFetchDestination_Script && check.destination != PrFetchDestination_Style)
        return true;
    const PrFetchHeader* headers = check.headers->views.data;
    uint32_t count = check.headers->views.count;
    PrRawString types = prFetchHeaderListCombined(headers, count, "content-type");
    PrRawString options = prFetchHeaderListCombined(headers, count, "x-content-type-options");
    PrMimeType* type = nullptr;
    prFetchExtractMimeType(prRawStringView(&types), &type);
    bool blocked = prFetchIsBlockedByMimeType(check.destination, type, prFetchIsNoSniff(prRawStringView(&options)));
    prMimeTypeDestroy(type);
    prRawStringReset(&types);
    prRawStringReset(&options);
    return !blocked;
}

} // namespace

void fetchHeadersAdd(FetchHeaderList* list, PrStringView name, PrStringView value) {
    const PrRawString* names = list->names.data;
    const PrRawString* values = list->values.data;
    list->names.push(prRawStringCopy(name));
    list->values.push(prRawStringCopy(value));
    // A short string is held inside its PrRawString, so the views of every header move with the arrays.
    if (list->names.data != names || list->values.data != values) {
        list->views.clear();
        for (uint32_t i = 0; i + 1 < list->names.count; ++i)
            list->views.push(PrFetchHeader{
                prRawStringView(&list->names.data[i]),
                prRawStringView(&list->values.data[i]),
            });
    }
    list->views.push(PrFetchHeader{prRawStringView(&list->names.last()), prRawStringView(&list->values.last())});
}

void fetchHeadersAppend(FetchHeaderList* list, const PrFetchHeader* PR_NULLABLE headers, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        fetchHeadersAdd(list, headers[i].name, headers[i].value);
}

void fetchHeadersClear(FetchHeaderList* list) {
    for (uint32_t i = 0; i < list->names.count; ++i) {
        prRawStringReset(&list->names.data[i]);
        prRawStringReset(&list->values.data[i]);
    }
    list->names.clear();
    list->values.clear();
    list->views.clear();
}

void fetchHeadersReset(FetchHeaderList* list) {
    fetchHeadersClear(list);
    list->names.reset();
    list->values.reset();
    list->views.reset();
}

PrStringView fetchHeadersFind(const FetchHeaderList* list, PrStringView name) {
    for (const PrFetchHeader& header : list->views) {
        if (prAsciiEqualsFold(header.name, name))
            return header.value;
    }
    return PrStringView{nullptr, 0};
}

PrStringView fetchHeadersFindOnly(const FetchHeaderList* list, PrStringView name) {
    PrStringView found{nullptr, 0};
    for (const PrFetchHeader& header : list->views) {
        if (!prAsciiEqualsFold(header.name, name))
            continue;
        if (found.data != nullptr)
            return PrStringView{nullptr, 0};
        found = header.value;
    }
    return found;
}

bool fetchPassesCors(const FetchHeaderList* headers, PrFetchCredentials credentials, PrStringView origin) {
    PrStringView allowed = fetchHeadersFindOnly(headers, "access-control-allow-origin");
    if (allowed.data == nullptr)
        return false;
    bool include = credentials == PrFetchCredentials_Include;
    if (!include && allowed == "*")
        return true;
    if (allowed != origin)
        return false;
    return !include || fetchHeadersFindOnly(headers, "access-control-allow-credentials") == "true";
}

bool fetchIncludesCredentials(PrFetchCredentials credentials, PrFetchMode mode, PrFetchEmbedderPolicy embedderPolicy,
        PrFetchResponseType tainting) {
    bool same = tainting == PrFetchResponseType_Basic;
    bool included = credentials == PrFetchCredentials_Include || (credentials == PrFetchCredentials_SameOrigin && same);
    bool allowed = mode != PrFetchMode_NoCors || embedderPolicy != PrFetchEmbedderPolicy_Credentialless || same;
    return included && allowed;
}

bool fetchAdmitsResponse(const FetchResponseCheck& check) {
    if (check.tainting == PrFetchResponseType_Cors &&
            !fetchPassesCors(check.headers, check.credentials, check.corsOrigin))
        return false;
    if (check.tainting == PrFetchResponseType_Opaque) {
        PrFetchCorpCheckDesc desc{
            .origin = check.origin,
            .embedderPolicy = check.embedderPolicy,
            .url = check.url,
            .policy = fetchHeadersFindOnly(check.headers, "cross-origin-resource-policy"),
        };
        if (check.includesCredentials)
            desc.flags = PrFetchCorpCheckFlag_IncludesCredentials;
        if (!prFetchCrossOriginResourcePolicyAllows(&desc))
            return false;
    }
    return check.redirectFollowed || passesMimeTypeChecks(check);
}

} // namespace pr_impl
