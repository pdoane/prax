// What the HTTP backends share: the rules for the request that prHttpExchangeCreate is given.

#pragma once

#include "pr/base.h"
#include "pr/http.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/url.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Checks the request that `desc` describes, and writes its parsed URL, which the caller destroys, to `*url`. Returns
// what prHttpExchangeCreate returns for one that no source sends, leaving `*url` null.
PrStatus httpSharedRequestCheck(const PrHttpRequestDesc* desc, PrUrl* PR_NULLABLE* PR_NONNULL url);

// Returns the request's method, which is GET for the null view.
PrStringView httpSharedRequestMethod(const PrHttpRequestDesc* desc);

// Returns the port that a URL of http or https names, or its scheme's own.
uint16_t httpSharedUrlPort(const PrUrl* url);

// Returns true for a field that frames the message or its connection, which the source writes in place of the client.
bool httpSharedFieldIsFraming(PrStringView name);

// Returns true if `text` is a token (rfc 9110 section 5.6.2), as the names of methods and fields are.
bool httpSharedIsToken(PrStringView text);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
