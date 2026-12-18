// The language servers that the editor runs: a process of the server's program for a workspace, and the protocol's
// client over its pipes.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/lsp.h"
#include "pr/process.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_editor.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A server that the application added: the languages that it serves, and the program that runs it.
struct TextEditorServerConfig {
    RawArray<PrRawString> languages;
    PrRawString program;
    RawArray<PrRawString> arguments;
};

// A server that runs for one workspace.
struct TextEditorServer {
    uint32_t config;                // by index of the editor's configs
    PrRawString root;               // the workspace's folder
    PrProcess* PR_NULLABLE process; // null if the program could not start
    PrLspClient* client;
    PrRawString message;              // what the server last asked the user to see (window/showMessage), or empty
    RawArray<uint8_t> chunk;
    PrClockTime endBy;                // once the server ends, the time by which it must have exited
};

// Starts the server of `config` for the workspace at `root` by `launcher`, whose threads wake `app`. A program that
// cannot start, or no launcher, leaves a server whose state is Failed.
TextEditorServer* textEditorServerCreate(const TextEditorServerConfig& config, uint32_t index, PrStringView root,
    PrProcessLauncher* PR_NULLABLE launcher, PrApp* PR_NULLABLE app);

// Asks the server to exit, which it has until a short time after `now` to do (textEditorServerEnded).
void textEditorServerEnd(TextEditorServer* server, PrClockTime now);

// Pumps a server that textEditorServerEnd ended, and returns true once it exited or its time to passed by `now`, when
// it is ready to destroy.
bool textEditorServerEnded(TextEditorServer* server, PrClockTime now);

// Frees the server, and ends its process at once if it still runs.
void textEditorServerDestroy(TextEditorServer* server);

// Gives the client what the process sent. Returns true if anything arrived.
bool textEditorServerPump(TextEditorServer* server);

// Returns where the server stands.
PrTextEditorServerState textEditorServerState(const TextEditorServer* server);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
