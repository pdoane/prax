// Courier's protocol logs: what a connection to a server sends and receives, line by line, for diagnosing account
// problems. A log omits sign-in credentials but contains all other mail traffic, so it stays on the user's machine
// unless they choose to share it.

#pragma once

#include "pr/file.h"
#include "pr/net.h"
#include "pr/string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace courier {

using namespace pr;

// A connection's protocol, which determines how its log is redacted (prImapRedactClientLine, prSmtpRedactClientLine).
enum {
    TraceProtocol_Imap,
    TraceProtocol_Smtp,
};
typedef uint8_t TraceProtocol;

// Returns `name` as the name of a file in a directory, whatever it holds: each byte that is not an ASCII letter or
// digit, "@", ".", "-" or "_" is written as "_", and a name of dots alone, which would name the directory or its
// parent, gets a "_" after them.
String traceFileName(PrStringView name);

// Returns `stream` if `directory` is empty. Otherwise returns a stream wrapping it that appends each line sent and
// received to `<directory>/<name>.log` of `fs`, prefixed by "C: " or "S: ", with `protocol`'s sign-in credentials
// redacted. `name` is written as traceFileName writes it, so that the log stays in `directory` whatever names it.
PrNetStream* traceConnection(PrNetStream* stream, PrFileSystem* fs, PrStringView directory, PrStringView name,
    TraceProtocol protocol);

} // namespace courier

PR_ASSUME_NONNULL_END
