// URL and URLSearchParams.
//
// url - https://url.spec.whatwg.org/

#include "pr/url.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/string_ops.h"
#include "pr/text_buffer.h"
#include "pr/utf8.h"
#include "pr/utf8_views.h"

#include "url/src/url_percent.h"
#include "url/src/url_public_suffix.h"
#include "url/src/url_record.h"

namespace pr_impl {

namespace {

PrStringView withoutPrefix(PrStringView value, char prefix) {
    return value.size != 0 && value.data[0] == prefix ? prStringFrom(value, 1) : value;
}

bool matches(const UrlPair* pair, PrStringView name, PrStringView value) {
    return prRawStringView(&pair->name) == name && (value.data == nullptr || prRawStringView(&pair->value) == value);
}

// Maps code points to the order of their UTF-16 code units. The BMP above the surrogates sorts above every
// supplementary code point.
uint32_t utf16Order(uint32_t codePoint) {
    return codePoint >= 0xe000 && codePoint <= 0xffff ? codePoint + 0x110000 : codePoint;
}

bool lessUtf16(PrStringView a, PrStringView b) {
    size_t i = 0;
    size_t j = 0;
    while (i < a.size && j < b.size) {
        uint32_t x;
        uint32_t y;
        i += prWtf8Decode(a, i, &x);
        j += prWtf8Decode(b, j, &y);
        if (x != y)
            return utf16Order(x) < utf16Order(y);
    }
    return i == a.size && j != b.size;
}

void appendPair(UrlSearchParams* params, PrStringView name, PrStringView value) {
    params->pairs.push(UrlPair{prRawStringCopy(name), prRawStringCopy(value)});
}

void erasePair(UrlSearchParams* params, uint32_t index) {
    prRawStringReset(&params->pairs.data[index].name);
    prRawStringReset(&params->pairs.data[index].value);
    params->pairs.erase(index);
}

PrStatus setHref(PrUrl* url, PrStringView value) {
    PrUrl* parsed = nullptr;
    PrStatus status = urlParse(value, nullptr, PrCharset_Utf8, &parsed);
    if (status != PrStatus_Ok)
        return status;
    PrUrlSearchParams* params = url->searchParams;
    url->searchParams = nullptr;
    Url previous = *url;
    *url = *parsed;
    *parsed = PrUrl{previous};
    urlDestroy(parsed);
    url->searchParams = params;
    if (params != nullptr)
        urlSearchParamsParse(params, prRawStringView(&url->query));
    return PrStatus_Ok;
}

void setProtocol(PrUrl* url, PrStringView value) {
    PrTextBuffer input = {};
    prTextBufferAppend(&input, value);
    prTextBufferAppendChar(&input, ':');
    urlParseFrom(url, prTextBufferView(&input), UrlState_SchemeStart);
    prTextBufferReset(&input);
}

// Sets the username or the password. A URL that cannot have credentials is left unchanged.
void setCredential(Url* url, PrRawString* credential, PrStringView value) {
    if (urlCannotHaveCredentials(url))
        return;
    PrTextBuffer encoded = {};
    urlAppendPercentEncoded(&encoded, value, PrUrlPercentEncodeSet_Userinfo);
    prRawStringReset(credential);
    *credential = prTextBufferTake(&encoded);
}

void setHost(PrUrl* url, PrStringView value) {
    if (!url->opaquePath)
        urlParseFrom(url, value, UrlState_Host);
}

void setHostname(PrUrl* url, PrStringView value) {
    if (!url->opaquePath)
        urlParseFrom(url, value, UrlState_Hostname);
}

void setPort(PrUrl* url, PrStringView value) {
    if (urlCannotHaveCredentials(url))
        return;
    if (value.size == 0)
        url->hasPort = false;
    else
        urlParseFrom(url, value, UrlState_Port);
}

void setPathname(PrUrl* url, PrStringView value) {
    if (url->opaquePath)
        return;
    prRawStringReset(&url->path);
    urlParseFrom(url, value, UrlState_PathStart);
}

void setSearch(PrUrl* url, PrStringView value) {
    prRawStringReset(&url->query);
    PrStringView input = withoutPrefix(value, '?');
    if (value.size != 0) {
        url->query = prRawStringEmpty();
        urlParseFrom(url, input, UrlState_Query);
    }
    if (url->searchParams != nullptr)
        urlSearchParamsParse(url->searchParams, value.size != 0 ? input : "");
}

void setHash(PrUrl* url, PrStringView value) {
    prRawStringReset(&url->fragment);
    if (value.size == 0)
        return;
    url->fragment = prRawStringEmpty();
    urlParseFrom(url, withoutPrefix(value, '#'), UrlState_Fragment);
}

// Returns true if the serialized host is an IPv4 address. A host that ends in a number parses as one
// (url/#ends-in-a-number-checker), so no domain has a numeric last label.
bool isIpv4Host(PrStringView host) {
    if (host.size == 0 || !prAsciiIsDigit(host.data[host.size - 1]))
        return false;
    for (size_t i = 0; i < host.size; ++i) {
        if (!prAsciiIsDigit(host.data[i]) && host.data[i] != '.')
            return false;
    }
    return true;
}

// Returns true if the URL, whose scheme is not blob, has a tuple origin that is potentially trustworthy
// (secure-contexts/#is-origin-trustworthy): its scheme is https or wss, or its host is a loopback address, localhost,
// or a subdomain of localhost.
bool isTrustworthyTuple(const Url* url) {
    PrStringView scheme = prRawStringView(&url->scheme);
    bool tuple = scheme == "http" || scheme == "https" || scheme == "ws" || scheme == "wss" || scheme == "ftp";
    if (!tuple)
        return false;
    if (scheme == "https" || scheme == "wss")
        return true;
    PrStringView host = prRawStringView(&url->host);
    return host == "[::1]" || (isIpv4Host(host) && prStringStartsWith(host, "127.")) ||
        prAsciiEqualsFold(host, "localhost") || prAsciiEqualsFold(host, "localhost.") ||
        prAsciiEndsWithFold(host, ".localhost") || prAsciiEndsWithFold(host, ".localhost.");
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// Each function that takes text reads it as a USVString, as the URL Standard does, so each lone surrogate becomes
// U+FFFD (Utf8Views).

PrStatus prUrlCreate(PrStringView input, const PrUrl* PR_NULLABLE base, PrCharset charset,
        PrUrl* PR_NULLABLE* PR_NONNULL out) {
    Utf8Views<1> scalars;
    PrStatus status = urlParse(scalars.of(input), base, prCharsetOutput(charset), out);
    scalars.reset();
    return status;
}

PrUrl* prUrlClone(const PrUrl* url) {
    return urlClone(url);
}

void prUrlDestroy(PrUrl* PR_NULLABLE url) {
    urlDestroy(url);
}

PrRawString prUrlSerialize(const PrUrl* url, PrUrlSerialization serialization) {
    return urlSerialize(url, serialization);
}

PrRawString prUrlOrigin(const PrUrl* url) {
    return urlOrigin(url);
}

bool prUrlHasSameOrigin(const PrUrl* url, const PrUrl* other) {
    PrRawString a = urlOrigin(url);
    PrRawString b = urlOrigin(other);
    bool same = prRawStringView(&a) == prRawStringView(&b) && prRawStringView(&a) != "null";
    prRawStringReset(&a);
    prRawStringReset(&b);
    return same;
}

bool prUrlIsPotentiallyTrustworthy(const PrUrl* url) {
    PrStringView scheme = prUrlScheme(url);
    if (scheme == "about")
        return prUrlPath(url) == "blank" || prUrlPath(url) == "srcdoc";
    if (scheme == "data" || scheme == "file")
        return true;
    // A blob: URL's origin is that of the URL that its path holds.
    if (scheme == "blob") {
        PrUrl* inner = nullptr;
        bool trustworthy = urlParse(prUrlPath(url), nullptr, PrCharset_Utf8, &inner) == PrStatus_Ok &&
            (prUrlScheme(inner) == "http" || prUrlScheme(inner) == "https") && isTrustworthyTuple(inner);
        urlDestroy(inner);
        return trustworthy;
    }
    return isTrustworthyTuple(url);
}

PrStatus prUrlHostParse(PrStringView input, PrRawString* out) {
    Utf8Views<1> scalars;
    PrStatus status = urlHostParse(scalars.of(input), out);
    scalars.reset();
    return status;
}

PrStringView prUrlHostPublicSuffix(PrStringView host) {
    // A serialized IPv6 address is bracketed, and an IPv4 address ends in a number (url/#ends-in-a-number-checker),
    // which no domain does. An opaque host has no rules to match.
    if (host.size == 0 || host.data[0] == '[')
        return PrStringView{};
    PrStringView name = host;
    if (name.data[name.size - 1] == '.')
        name.size -= 1;
    size_t lastDot = name.size;
    while (lastDot != 0 && name.data[lastDot - 1] != '.')
        --lastDot;
    PrStringView last = prStringFrom(name, lastDot);
    bool numeric = last.size != 0;
    for (size_t i = 0; i < last.size && numeric; ++i)
        numeric = prAsciiIsDigit(last.data[i]);
    if (numeric || last.size == 0)
        return PrStringView{};
    // publicsuffix.org/list/: the prevailing rule is an exception if one matches, and otherwise the matching rule with
    // the most labels, or the implicit `*` rule. An exception's suffix is its name without its first label.
    size_t suffix = lastDot;
    for (size_t at = name.size;;) {
        size_t start = at;
        // `start` is where the candidate of one more label begins, or 0 for the whole name.
        while (start != 0 && name.data[start - 1] != '.')
            --start;
        PrStringView candidate = prStringFrom(name, start);
        UrlSuffixRuleFlags rules = urlSuffixRules(candidate);
        if ((rules & UrlSuffixRuleFlag_Exception) != 0) {
            suffix = at == name.size ? start : at + 1;
            break;
        }
        if ((rules & UrlSuffixRuleFlag_Exact) != 0)
            suffix = start;
        // A wildcard rule for the candidate makes the candidate and one more label a suffix.
        if ((rules & UrlSuffixRuleFlag_Wildcard) != 0 && start != 0) {
            size_t more = start - 1;
            while (more != 0 && name.data[more - 1] != '.')
                --more;
            PrStringView wider = prStringFrom(name, more);
            if ((urlSuffixRules(wider) & UrlSuffixRuleFlag_Exception) == 0)
                suffix = more;
        }
        if (start == 0)
            break;
        at = start - 1;
    }
    return prStringFrom(host, suffix);
}

PrStringView prUrlHostRegistrableDomain(PrStringView host) {
    PrStringView suffix = prUrlHostPublicSuffix(host);
    if (suffix.data == nullptr || suffix.size == host.size)
        return PrStringView{};
    size_t start = host.size - suffix.size - 1;
    while (start != 0 && host.data[start - 1] != '.')
        --start;
    return prStringFrom(host, start);
}

bool prUrlHostsAreSchemelesslySameSite(PrStringView a, PrStringView b) {
    PrStringView domainA = prUrlHostRegistrableDomain(a);
    PrStringView domainB = prUrlHostRegistrableDomain(b);
    if (domainA.data == nullptr)
        return a == b && domainB.data == nullptr;
    return domainB.data != nullptr && domainA == domainB;
}

PrStringView prUrlScheme(const PrUrl* url) {
    return prRawStringView(&url->scheme);
}

PrStringView prUrlUsername(const PrUrl* url) {
    return prRawStringView(&url->username);
}

PrStringView prUrlPassword(const PrUrl* url) {
    return prRawStringView(&url->password);
}

PrStringView prUrlHost(const PrUrl* url) {
    return prRawStringView(&url->host);
}

PrStringView prUrlPath(const PrUrl* url) {
    return prRawStringView(&url->path);
}

PrStringView prUrlQuery(const PrUrl* url) {
    return prRawStringView(&url->query);
}

PrStringView prUrlFragment(const PrUrl* url) {
    return prRawStringView(&url->fragment);
}

int32_t prUrlPort(const PrUrl* url) {
    return url->hasPort ? int32_t(url->port) : -1;
}

PrRawString prUrlComponent(const PrUrl* url, PrUrlComponent component) {
    PrTextBuffer text = {};
    PrStringView host = prRawStringView(&url->host);
    switch (component) {
        case PrUrlComponent_Href: return urlSerialize(url, PrUrlSerialization_Whole);
        case PrUrlComponent_Origin: return urlOrigin(url);
        case PrUrlComponent_Protocol:
            prTextBufferAppend(&text, prRawStringView(&url->scheme));
            prTextBufferAppendChar(&text, ':');
            break;
        case PrUrlComponent_Username:
            prTextBufferAppend(&text, prRawStringView(&url->username));
            break;
        case PrUrlComponent_Password:
            prTextBufferAppend(&text, prRawStringView(&url->password));
            break;
        case PrUrlComponent_Host:
            prTextBufferAppend(&text, host);
            if (host.data != nullptr && url->hasPort) {
                prTextBufferAppendChar(&text, ':');
                prTextBufferAppendU64(&text, url->port, 10);
            }
            break;
        case PrUrlComponent_Hostname:
            prTextBufferAppend(&text, host);
            break;
        case PrUrlComponent_Port:
            if (url->hasPort)
                prTextBufferAppendU64(&text, url->port, 10);
            break;
        case PrUrlComponent_Pathname:
            prTextBufferAppend(&text, prRawStringView(&url->path));
            break;
        case PrUrlComponent_Search:
        case PrUrlComponent_Hash: {
            const PrRawString* part = component == PrUrlComponent_Search ? &url->query : &url->fragment;
            if (!prRawStringIsEmpty(part)) {
                prTextBufferAppendChar(&text, component == PrUrlComponent_Search ? '?' : '#');
                prTextBufferAppend(&text, prRawStringView(part));
            }
            break;
        }
        default:
            break;
    }
    return prTextBufferTake(&text);
}

PrStatus prUrlSetComponent(PrUrl* url, PrUrlComponent component, PrStringView value) {
    Utf8Views<1> scalars;
    PrStringView valueUtf8 = scalars.of(value);
    PrStatus status = PrStatus_Ok;
    switch (component) {
        case PrUrlComponent_Href: status = setHref(url, valueUtf8); break;
        case PrUrlComponent_Origin: status = PrStatus_ReadOnly; break;
        case PrUrlComponent_Protocol: setProtocol(url, valueUtf8); break;
        case PrUrlComponent_Username: setCredential(url, &url->username, valueUtf8); break;
        case PrUrlComponent_Password: setCredential(url, &url->password, valueUtf8); break;
        case PrUrlComponent_Host: setHost(url, valueUtf8); break;
        case PrUrlComponent_Hostname: setHostname(url, valueUtf8); break;
        case PrUrlComponent_Port: setPort(url, valueUtf8); break;
        case PrUrlComponent_Pathname: setPathname(url, valueUtf8); break;
        case PrUrlComponent_Search: setSearch(url, valueUtf8); break;
        default: setHash(url, valueUtf8); break;
    }
    scalars.reset();
    return status;
}

void prUrlSetQuery(PrUrl* url, PrStringView query) {
    prRawStringReset(&url->query);
    if (query.data != nullptr)
        url->query = prRawStringCopy(query);
    if (url->searchParams != nullptr)
        urlSearchParamsParse(url->searchParams, query.data != nullptr ? query : "");
}

PrUrlSearchParams* prUrlSearchParams(PrUrl* url) {
    if (url->searchParams == nullptr) {
        url->searchParams = allocZeroed<PrUrlSearchParams>();
        url->searchParams->url = url;
        urlSearchParamsParse(url->searchParams, prRawStringView(&url->query));
    }
    return url->searchParams;
}

PrUrlSearchParams* prUrlSearchParamsCreate(void) {
    return allocZeroed<PrUrlSearchParams>();
}

void prUrlSearchParamsDestroy(PrUrlSearchParams* PR_NULLABLE params) {
    PR_ASSERT(params == nullptr || params->url == nullptr);
    urlSearchParamsDestroy(params);
}

PrUrl* PR_NULLABLE prUrlSearchParamsUrl(const PrUrlSearchParams* params) {
    return params->url;
}

void prUrlSearchParamsParse(PrUrlSearchParams* params, PrStringView input) {
    Utf8Views<1> scalars;
    urlSearchParamsParse(params, scalars.of(input));
    scalars.reset();
    urlSearchParamsUpdate(params);
}

PrRawString prUrlSearchParamsToString(const PrUrlSearchParams* params, PrCharset charset) {
    return urlSearchParamsSerialize(params, prCharsetOutput(charset));
}

uint32_t prUrlSearchParamsSize(const PrUrlSearchParams* params) {
    return params->pairs.count;
}

PrStringView prUrlSearchParamsNameAt(const PrUrlSearchParams* params, uint32_t index) {
    PR_ASSERT(index < params->pairs.count);
    return prRawStringView(&params->pairs.data[index].name);
}

PrStringView prUrlSearchParamsValueAt(const PrUrlSearchParams* params, uint32_t index) {
    PR_ASSERT(index < params->pairs.count);
    return prRawStringView(&params->pairs.data[index].value);
}

PrStringView prUrlSearchParamsGet(const PrUrlSearchParams* params, PrStringView name) {
    Utf8Views<1> scalars;
    PrStringView nameUtf8 = scalars.of(name);
    PrStringView valueUtf8 = {};
    bool found = false;
    for (uint32_t i = 0; i < params->pairs.count && !found; ++i) {
        found = matches(&params->pairs.data[i], nameUtf8, PrStringView{});
        if (found)
            valueUtf8 = prRawStringView(&params->pairs.data[i].value);
    }
    scalars.reset();
    return valueUtf8;
}

bool prUrlSearchParamsHas(const PrUrlSearchParams* params, PrStringView name, PrStringView value) {
    Utf8Views<2> scalars;
    PrStringView nameUtf8 = scalars.of(name);
    PrStringView valueUtf8 = scalars.of(value);
    bool found = false;
    for (uint32_t i = 0; i < params->pairs.count && !found; ++i)
        found = matches(&params->pairs.data[i], nameUtf8, valueUtf8);
    scalars.reset();
    return found;
}

void prUrlSearchParamsAppend(PrUrlSearchParams* params, PrStringView name, PrStringView value) {
    Utf8Views<2> scalars;
    PrStringView nameUtf8 = scalars.of(name);
    appendPair(params, nameUtf8, scalars.of(value));
    scalars.reset();
    urlSearchParamsUpdate(params);
}

void prUrlSearchParamsDelete(PrUrlSearchParams* params, PrStringView name, PrStringView value) {
    Utf8Views<2> scalars;
    PrStringView nameUtf8 = scalars.of(name);
    PrStringView valueUtf8 = scalars.of(value);
    for (uint32_t i = params->pairs.count; i != 0; --i) {
        if (matches(&params->pairs.data[i - 1], nameUtf8, valueUtf8))
            erasePair(params, i - 1);
    }
    scalars.reset();
    urlSearchParamsUpdate(params);
}

void prUrlSearchParamsSet(PrUrlSearchParams* params, PrStringView name, PrStringView value) {
    Utf8Views<2> scalars;
    PrStringView nameUtf8 = scalars.of(name);
    PrStringView valueUtf8 = scalars.of(value);
    bool found = false;
    for (uint32_t i = 0; i < params->pairs.count;) {
        UrlPair* pair = &params->pairs.data[i];
        if (!matches(pair, nameUtf8, PrStringView{})) {
            ++i;
        } else if (!found) {
            prRawStringReplace(&pair->value, valueUtf8);
            found = true;
            ++i;
        } else {
            erasePair(params, i);
        }
    }
    if (!found)
        appendPair(params, nameUtf8, valueUtf8);
    scalars.reset();
    urlSearchParamsUpdate(params);
}

void prUrlSearchParamsSort(PrUrlSearchParams* params) {
    // A stable sort by code units, so that the pairs of a name keep their order (url/#dom-urlsearchparams-sort).
    RawArray<UrlPair>* pairs = &params->pairs;
    stableSortItems(Span<UrlPair>{pairs->data, pairs->count}, [](const UrlPair& a, const UrlPair& b) {
        return lessUtf16(prRawStringView(&a.name), prRawStringView(&b.name));
    });
    urlSearchParamsUpdate(params);
}
