// A source of HTTP exchanges by Android's own client.

#pragma once

#include "pr/base.h"
#include "pr/http.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a source that sends each request through the system's HttpURLConnection and HttpsURLConnection, as an
// application written in Java does: over the proxy and the VPN that the system uses, and to the hosts and the roots
// that the application's network security configuration allows. An http: request that the configuration forbids fails
// with Blocked. The source resolves and connects through the system, so it takes only the loop of `desc`'s network and
// none of its TLS source.
//
// The system keeps the connections, which it shares among the process's sources, and closes idle ones by limits of its
// own, so the source's limits count the exchanges that it runs at once, and it ignores its idle timeout. The system
// writes fields that a request leaves out: a User-Agent, which names the device's model, and for content a Content-Type
// of application/x-www-form-urlencoded. A request that names no content coding says that it accepts none.
//
// An exchange returns NotSupported for a method other than GET, HEAD, POST, PUT, PATCH, DELETE, OPTIONS and TRACE, and
// for content in a GET, a HEAD or a TRACE.
//
// Returns null for host rules and for a source that connects only to public addresses, since the system connects where
// it resolves a name to, and null in a process without a Java virtual machine, such as a program that the shell runs
// (pr/android_java.h), or whose package lacks the backend's classes. `desc`'s network must outlive the source.
PrHttp* PR_NULLABLE prHttpAndroidCreate(const PrHttpDesc* desc);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
