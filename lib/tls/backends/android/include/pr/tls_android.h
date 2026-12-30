// TLS sessions by Android's Java classes, over streams.

#pragma once

#include "pr/base.h"
#include "pr/tls.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Creates a source of sessions on `net`, each of which runs the system's SSLEngine over a stream: the transport that
// the session is given, or a connection that it makes on `net`. Certificates are verified by the system against the
// roots that the application trusts, as its network security configuration says, and the session's anchors. A session
// answers its peer's close_notify with its own, so it sends nothing after End. `net` must outlive the source.
//
// Returns null in a process without a Java virtual machine, such as a program that the shell runs (pr/android_java.h),
// or whose package lacks the backend's classes.
PrTls* PR_NULLABLE prTlsAndroidCreate(PrNet* net);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
