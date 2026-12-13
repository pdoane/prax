// The plaintext SMTP exchange that comes before TLS on a submission port that uses STARTTLS (RFC 3207), run as a TLS
// session's prelude (pr/tls.h). It reads the server's greeting, sends EHLO, and sends STARTTLS if the server offers it.
// Its EHLO names the client by the address literal of the loopback address, since anything that the client sends before
// TLS can be read on the way: the client's own domain goes in the EHLO after TLS (pr/smtp.h). The exchange fails if the
// server refuses either command, does not offer STARTTLS, or sends anything more before TLS starts. An SMTP client over
// the secured session must be created as already greeted (pr/smtp.h).
//
// RFC 3207 - https://www.rfc-editor.org/rfc/rfc3207

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"
#include "pr/tls.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// An exchange. It may be used from any thread.
typedef struct PrSmtpStartTls PrSmtpStartTls;

// Creates an exchange, of which the caller holds one reference.
PrSmtpStartTls* prSmtpStartTlsCreate(void);

// Adds a reference to the exchange, which prSmtpStartTlsRelease drops. The exchange is freed when the last is released.
void prSmtpStartTlsRetain(PrSmtpStartTls* exchange);
void prSmtpStartTlsRelease(PrSmtpStartTls* PR_NULLABLE exchange);

// Returns the exchange as a prelude for a TLS session (PrTlsSessionDesc), with a reference that the session holds. An
// exchange can be the prelude of only one session.
PrTlsPrelude prSmtpStartTlsPrelude(PrSmtpStartTls* exchange);

// Returns why the exchange failed, including the server's reply if the server refused, or empty if it has not failed.
// It may be read on any thread, while the exchange runs on another, and once it is not empty it does not change. The
// view remains valid while the caller holds its reference.
PrStringView prSmtpStartTlsFailure(const PrSmtpStartTls* exchange);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
