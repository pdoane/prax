// The sessions of the prax CLI: the applications that `prax run` launched, each with a supervisor that keeps its output
// and its exit.
//
// A session is a directory of the user's temporary directory, prax/sessions/<id>, which holds:
// - session.json, the session's record, which `prax run` writes and the supervisor updates: what runs, in which
//   workspace, the supervisor's and the application's ids, when the application started, and how it ended;
// - output.log, the application's standard output and error, and the supervisor's own lines;
// - <pid>.json, the record that the application's host writes while automation listens (pr/app_host.h), which says
//   where its endpoint is and the token that it requires.
//
// The application's id and start time together name its process, as the system reuses an id. A session belongs to the
// workspace that it was launched from: the root of the git checkout or worktree that holds the working directory, or
// the working directory itself outside one. A name resolves only among the sessions of the workspace, so the sessions
// of two worktrees never collide.

#pragma once

#include "pr/array.h"
#include "pr/base.h"
#include "pr/file.h"
#include "pr/process.h"
#include "pr/string.h"

PR_ASSUME_NONNULL_BEGIN

namespace prax {

using namespace pr;

// What a session's record holds.
struct Session {
    String id;
    String name;                    // the application's name: its binary's, unless `prax run --name` gave another
    String workspace;
    String directory;               // the session's own
    String binary;                  // the absolute path of the program
    Array<String> arguments;
    PrTimeSystem created{};         // when `prax run` made the session
    uint32_t supervisor = 0;        // the supervisor's system id, once it runs

    // The `prax run` in the foreground that the session lives as long as, and when it started, or zero for a session
    // that runs detached. The supervisor ends the application once that process is gone, as when it is interrupted.
    uint32_t attached = 0;
    PrTimeSystem attachedStarted{};

    uint32_t pid = 0;               // the application's system id, once it started
    PrTimeSystem started{};         // when the application started, as the system reports it
    bool ended = false;
    bool signaled = false;          // the application ended by a signal, whose number `code` holds
    int32_t code = 0;               // the status that it exited with
};

// What has become of a session.
enum {
    SessionState_Starting,          // the supervisor has not started the application yet
    SessionState_Running,
    SessionState_Ended,             // the supervisor saw the application end, and recorded how
    SessionState_Lost,              // the application is gone, and no supervisor recorded its end
};
typedef uint8_t SessionState;

// Returns the directory of `fs` that holds every session.
String sessionsRoot(PrFileSystem* fs);

// Returns the workspace of `directory` of `fs`: the nearest directory at or above it that holds .git, or `directory`
// itself.
String workspaceOf(PrFileSystem* fs, PrStringView directory);

// Returns a new session's id: its name and a random suffix.
String sessionNewId(PrStringView name);

// Reads the record of the session in `directory` of `fs`. Returns false if there is none, or it does not parse.
bool sessionRead(PrFileSystem* fs, PrStringView directory, Session* out);

// Writes the session's record to `fs`, in place of the one before.
bool sessionWrite(PrFileSystem* fs, const Session& session);

// Returns the sessions of `workspace` on `fs`, the most recently created first.
Array<Session> sessionsOf(PrFileSystem* fs, PrStringView workspace);

// Returns what has become of the session, asking the system whether its application still runs.
SessionState sessionState(PrProcessLauncher* launcher, const Session& session);

// Returns the path of the session's output.
String sessionLog(const Session& session);

// Returns the path of the record that the application's host wrote on `fs`, or empty while there is none.
String sessionEndpointRecord(PrFileSystem* fs, const Session& session);

// Returns true if the process `id` that started at `started` still runs. A `started` of zero ticks matches any process.
bool processRuns(PrProcessLauncher* launcher, uint32_t id, PrTimeSystem started);

// Returns the session that `name` names among the sessions of `workspace` on `fs`: the session of that id, or else the
// most recent session of that name that runs, or else, if `includeEnded`, the most recent of that name. Returns false
// if none does.
bool sessionResolve(PrProcessLauncher* launcher, PrFileSystem* fs, PrStringView workspace, PrStringView name,
    bool includeEnded, Session* out);

} // namespace prax

PR_ASSUME_NONNULL_END
