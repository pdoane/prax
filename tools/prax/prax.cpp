// prax: the command line of Prax's applications. It launches an application under a supervisor that keeps its output
// and its exit, and drives it through the commands that its host serves over MCP (pr/app_host.h, pr/mcp_client.h).
//
// Usage:
//   prax run [--detach] [--replace] [--name NAME] [--timeout SECONDS] <binary> [arguments...]
//   prax ps [--json]
//   prax stop <app>
//   prax tools <app> [--json]
//   prax call <app> <tool> [key=value...] [--json ARGUMENTS] [--out PATH] [--raw]
//   prax logs <app> [--follow]
//   prax mcp <app>
//
// `run` makes a session (session.h) and starts its supervisor detached, which starts the application with automation
// on, and returns once the application's host listens. Without --detach, it then prints the application's output until
// the application ends, and exits with its status. --replace stops the workspace's running sessions of the same name
// first, which otherwise refuse a second. The application inherits the environment, so PR_APP_NO_ACTIVATE=1 keeps it
// from taking the focus.
//
// <app> names a session of the workspace: by its id, or by its name, the most recent of which that runs. `logs` also
// reads a session that ended. `call` takes the tool's arguments as key=value, whose value is the text for a parameter
// that the tool's schema says is a string, and otherwise JSON if it reads as JSON and the text if not, and as a JSON
// object, which the pairs add to. It prints the structured result, or the text, and writes an image to --out, or to a
// file of the session, whose path it prints. A result that is an error exits with
// 1. `mcp` bridges a client that speaks MCP over its standard streams, a message a line, to the application.

#include "pr/base64.h"
#include "pr/blob.h"
#include "pr/clock_select.h"
#include "pr/construct.h"
#include "pr/environment.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/file_select.h"
#include "pr/float_convert.h"
#include "pr/format.h"
#include "pr/http.h"
#include "pr/http_select.h"
#include "pr/json.h"
#include "pr/mcp_client.h"
#include "pr/net.h"
#include "pr/net_select.h"
#include "pr/print.h"
#include "pr/process.h"
#include "pr/process_select.h"
#include "pr/raw_string.h"
#include "pr/stdio.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/time.h"

#include "tools/prax/session.h"

namespace prax {

namespace {

// What main composes for the commands: the system's processes and its files.
struct Services {
    PrClock* clock;
    PrProcessLauncher* launcher;
    PrFileSystem* files;
};

// How long `run` waits for the application's host to listen, how long a call waits for its answer, and how long `stop`
// waits for the application to quit before it ends it, in milliseconds.
constexpr double kListenWait = 30000;
constexpr double kCallWait = 120000;
constexpr double kQuitWait = 10000;

// How long the supervisor waits for the output of an application that exited to end, in milliseconds.
constexpr double kDrainWait = 2000;

// How often a wait looks again, in milliseconds.
constexpr double kPoll = 50;

constexpr PrStringView kUsage =
    "usage: prax run [--detach] [--replace] [--name NAME] [--timeout SECONDS] <binary> [arguments...]\n"
    "       prax ps [--json]\n"
    "       prax stop <app>\n"
    "       prax tools <app> [--json]\n"
    "       prax call <app> <tool> [key=value...] [--json ARGUMENTS] [--out PATH] [--raw]\n"
    "       prax logs <app> [--follow]\n"
    "       prax mcp <app>\n";

// Returns the time on `clock`, in seconds since the Unix epoch.
String fileText(PrFileSystem* fs, PrStringView path) {
    String text;
    if (const PrBlob* blob = prFileOpen(fs, path)) {
        PrByteView bytes = prBlobBytes(blob);
        text = String(PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size});
        prBlobRelease(blob);
    }
    return text;
}

void writeOut(PrStringView text) {
    prStdioStreamWrite(PrStdioStream_Output, prStringBytes(text));
}

// The workspace of the working directory of `fs`.
String currentWorkspace(PrFileSystem* fs) {
    PrRawString directory = prFileWorkingDirectory(fs);
    String workspace = workspaceOf(fs, prRawStringView(&directory));
    prRawStringReset(&directory);
    return workspace;
}

// Returns the name of the application that `binary` runs: its file's name, without .exe.
String appName(PrStringView binary) {
    PrStringView name = prFilePathName(binary);
    if (prStringEndsWith(name, ".exe"))
        name = prStringSlice(name, 0, name.size - 4);
    return String(name);
}

// Returns how a session stands, for `ps`.
String stateText(const Session& session, SessionState state) {
    switch (state) {
        case SessionState_Starting:
            return String("starting");
        case SessionState_Running:
            return String("running");
        case SessionState_Ended:
            return session.signaled ? format("ended by signal {}", session.code) : format("exited {}", session.code);
        default:
            return String("lost");
    }
}

// Returns the status that a program exits with for a session that ended.
int exitStatus(const Session& session) {
    return session.signaled ? 128 + session.code : session.code;
}

// ---------------------------------------------------------------------------------------------------------------------
// The connection to an application

// A message on its way, which the network's loop answers and the program's thread waits for.
struct Pending {
    PrMutex mutex;
    PrCondition condition;
    bool done = false;
    PrStatus status = PrStatus_Ok;
    String text;
};

// An MCP client of a session's application, over a network and HTTP of its own, used on the network's loop.
struct Connection {
    const PrClock* clock = nullptr;
    PrNet* net = nullptr;
    PrHttp* PR_NULLABLE http = nullptr;
    PrMcpClient* PR_NULLABLE client = nullptr;
    uint64_t nextId = 1;
};

// What a function that runs on the loop receives.
struct OnLoop {
    Connection* connection;
    PrStringView url;
    PrStringView token;
};

// Connects to the endpoint that the session's record on `fs` names. Returns false, saying why in `error`, if there is
// none.
bool connect(Services& services, const Session& session, Connection* connection, String* error) {
    PrFileSystem* fs = services.files;
    String path = sessionEndpointRecord(fs, session);
    String record = path.isEmpty() ? String() : fileText(fs, path);
    PrJson* document = prJsonCreate();
    bool parsed = !record.isEmpty() && prJsonParse(document, record, nullptr);
    String url;
    String token;
    if (parsed) {
        url = prJsonString(document, prJsonMember(document, 0, "url"));
        token = prJsonString(document, prJsonMember(document, 0, "token"));
    }
    prJsonDestroy(document);
    if (url.isEmpty()) {
        *error = format("{} serves no automation: its host has not written where it listens", session.id);
        return false;
    }
    connection->clock = services.clock;
    connection->net = prNetCreate(PrNetBackend_Default, services.clock);
    OnLoop on{connection, url, token};
    prNetPostBlocking(connection->net, [](void* PR_NULLABLE context) {
        OnLoop& o = *static_cast<OnLoop*>(context);
        PrHttpDesc http{.net = o.connection->net};
        o.connection->http = prHttpCreate(PrHttpBackend_Default, &http);
        PrMcpClientDesc client{.http = o.connection->http, .url = o.url, .token = o.token};
        o.connection->client = prMcpClientCreate(&client);
    }, &on);
    return true;
}

void disconnect(Connection& connection) {
    if (connection.net == nullptr)
        return;
    prNetPostBlocking(connection.net, [](void* PR_NULLABLE context) {
        Connection& c = *static_cast<Connection*>(context);
        prMcpClientDestroy(c.client);
        prHttpDestroy(c.http);
    }, &connection);
    prNetDestroy(connection.net);
    connection.net = nullptr;
}

// What a request sends, on the loop, and the message on its way until it is done.
struct Sending {
    Connection* connection;
    String message;
    Pending* pending;
    PrMcpClientSend* PR_NULLABLE send = nullptr;
};

void sendOnLoop(void* PR_NULLABLE context) {
    Sending& s = *static_cast<Sending*>(context);
    PrMcpClientSendDesc desc{
        .message = s.message,
        .done = [](void* PR_NULLABLE context, PrStatus status, PrStringView text) {
            Pending& p = *static_cast<Pending*>(context);
            prMutexLock(&p.mutex);
            p.done = true;
            p.status = status;
            p.text = text;
            prConditionSignal(&p.condition);
            prMutexUnlock(&p.mutex);
        },
        .context = s.pending,
    };
    PrStatus status = prMcpClientSend(s.connection->client, &desc, &s.send);
    if (status != PrStatus_Ok) {
        prMutexLock(&s.pending->mutex);
        s.pending->done = true;
        s.pending->status = status;
        s.pending->text = "the request could not be sent";
        prConditionSignal(&s.pending->condition);
        prMutexUnlock(&s.pending->mutex);
    }
}

// Sends a request of `method` with `params` and waits for its response. Returns false, with what went wrong in `text`,
// if no response came.
bool request(Connection& connection, PrStringView method, PrStringView params, double wait, String* text) {
    PrJsonWriter* writer = prJsonWriterCreate();
    prMcpClientWriteRequest(writer, connection.nextId++, method, params);
    Pending pending;
    prMutexInit(&pending.mutex);
    prConditionInit(&pending.condition);
    Sending sending{&connection, String(prJsonWriterText(writer)), &pending};
    prJsonWriterDestroy(writer);
    prNetPostBlocking(connection.net, sendOnLoop, &sending);
    PrClockTime end = prClockNow(connection.clock) + wait;
    prMutexLock(&pending.mutex);
    while (!pending.done && prClockNow(connection.clock) < end)
        prConditionWaitFor(&pending.condition, &pending.mutex, end - prClockNow(connection.clock));
    bool done = pending.done;
    prMutexUnlock(&pending.mutex);
    // A request that is not answered in time is abandoned on the loop, which calls its done function, so that nothing
    // calls it once `pending` is gone.
    if (!done) {
        prNetPostBlocking(connection.net, [](void* PR_NULLABLE context) {
            Sending& s = *static_cast<Sending*>(context);
            prMutexLock(&s.pending->mutex);
            bool answered = s.pending->done;
            prMutexUnlock(&s.pending->mutex);
            if (!answered && s.send != nullptr)
                prMcpClientCancel(s.send);
        }, &sending);
    }
    prMutexLock(&pending.mutex);
    done = pending.done;
    PrStatus status = pending.status;
    *text = move(pending.text);
    prMutexUnlock(&pending.mutex);
    prConditionReset(&pending.condition);
    prMutexReset(&pending.mutex);
    if (!done) {
        *text = "the application did not answer in time";
        return false;
    }
    if (status != PrStatus_Ok) {
        if (text->isEmpty())
            *text = format("the request failed ({})", prStatusName(status));
        return false;
    }
    return true;
}

// Reads a response into `document`, and returns its result, or kPrJsonMissing with the error's message in `error`.
PrJsonValueIndex resultOf(PrJson* document, PrStringView response, String* error) {
    if (!prJsonParse(document, response, nullptr)) {
        *error = "the response does not parse";
        return kPrJsonMissing;
    }
    PrJsonValueIndex failure = prJsonMember(document, 0, "error");
    if (failure != kPrJsonMissing) {
        *error = prJsonString(document, prJsonMember(document, failure, "message"));
        return kPrJsonMissing;
    }
    return prJsonMember(document, 0, "result");
}

// Returns the session that `name` names, printing why if none does.
bool resolve(Services& services, PrStringView name, bool includeEnded, Session* out) {
    String workspace = currentWorkspace(services.files);
    if (sessionResolve(services.launcher, services.files, workspace, name, includeEnded, out))
        return true;
    printError("prax: no session of this workspace is {}{}\n", name, includeEnded ? "" : " that runs");
    return false;
}

// Waits until the session ends or is lost, for up to `wait` milliseconds. Returns true if it did.
bool waitForEnd(Services& services, Session* session, double wait) {
    PrClockTime end = prClockNow(services.clock) + wait;
    for (;;) {
        sessionRead(services.files, session->directory, session);
        SessionState state = sessionState(services.launcher, *session);
        if (state == SessionState_Ended || state == SessionState_Lost)
            return true;
        if (prClockNow(services.clock) > end)
            return false;
        prThreadSleep(kPoll);
    }
}

// Asks the session's application to quit, and ends it if it does not. Returns true once it is gone.
bool stopSession(Services& services, Session* session) {
    Connection connection;
    String error;
    if (connect(services, *session, &connection, &error)) {
        String text;
        request(connection, "tools/call", R"({"name":"app.quit"})", kQuitWait, &text);
        disconnect(connection);
        if (waitForEnd(services, session, kQuitWait))
            return true;
    }
    if (session->pid != 0)
        prProcessLauncherEnd(services.launcher, session->pid);
    return waitForEnd(services, session, kQuitWait);
}

// Prints the log of the session on `fs` from `offset` on, and returns the offset past what it printed.
size_t printLog(PrFileSystem* fs, const Session& session, size_t offset) {
    const PrBlob* blob = prFileOpen(fs, sessionLog(session));
    if (blob == nullptr)
        return offset;
    PrByteView bytes = prBlobBytes(blob);
    if (bytes.size > offset)
        prStdioStreamWrite(PrStdioStream_Output, PrByteView{bytes.data + offset, bytes.size - offset});
    size_t end = bytes.size > offset ? bytes.size : offset;
    prBlobRelease(blob);
    return end;
}

// Prints the log as it grows until the session ends, and returns the session's exit status.
int followLog(Services& services, Session* session) {
    size_t offset = 0;
    for (;;) {
        offset = printLog(services.files, *session, offset);
        sessionRead(services.files, session->directory, session);
        SessionState state = sessionState(services.launcher, *session);
        if (state == SessionState_Ended || state == SessionState_Lost) {
            printLog(services.files, *session, offset);
            return state == SessionState_Ended ? exitStatus(*session) : 1;
        }
        prThreadSleep(200);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The commands

int commandRun(Services& services, Span<const PrStringView> arguments) {
    bool detach = false;
    bool replace = false;
    String name;
    double wait = kListenWait;
    uint32_t at = 0;
    for (; at < arguments.count() && prStringStartsWith(arguments[at], "--"); ++at) {
        PrStringView option = arguments[at];
        if (option == "--detach") {
            detach = true;
        } else if (option == "--replace") {
            replace = true;
        } else if ((option == "--name" || option == "--timeout") && at + 1 < arguments.count()) {
            if (option == "--name")
                name = arguments[++at];
            else if (double seconds = 0; prF64ParsePrefix(arguments[++at], &seconds) != 0 && seconds > 0)
                wait = seconds * 1000;
        } else {
            printError("{}", kUsage);
            return 2;
        }
    }
    if (at == arguments.count()) {
        printError("{}", kUsage);
        return 2;
    }
    PrRawString directory = prFileWorkingDirectory(services.files);
    String cwd(prRawStringView(&directory));
    prRawStringReset(&directory);
    PrRawString absolute = prFilePathAbsolute(arguments[at], cwd);
    String binary(prRawStringView(&absolute));
    prRawStringReset(&absolute);
    PrFileInfo info{};
    if (!prFileInfo(services.files, binary, &info) || info.kind != PrFileKind_Regular) {
        printError("prax: {} is not a program\n", binary);
        return 2;
    }
    if (name.isEmpty())
        name = appName(binary);

    String workspace = workspaceOf(services.files, cwd);
    for (Session& running : sessionsOf(services.files, workspace)) {
        SessionState state = sessionState(services.launcher, running);
        if (running.name != name || (state != SessionState_Running && state != SessionState_Starting))
            continue;
        if (!replace) {
            printError("prax: {} already runs as {}; --replace stops it first\n", name, running.id);
            return 1;
        }
        if (!stopSession(services, &running))
            printError("prax: {} did not stop\n", running.id);
    }

    Session session;
    session.id = sessionNewId(name);
    session.name = name;
    session.workspace = workspace;
    session.directory = format("{}/{}", sessionsRoot(services.files), session.id);
    session.binary = binary;
    for (uint32_t i = at + 1; i < arguments.count(); ++i)
        session.arguments.push(String(arguments[i]));
    session.created = prClockSystemNow(services.clock);
    // In the foreground, the application lives as long as this program does.
    PrProcessInfo self{};
    PrProcessInfoFlags wanted = PrProcessInfoFlag_Executable | PrProcessInfoFlag_Started;
    prProcessLauncherInfo(services.launcher, prEnvironmentProcessId(), wanted, &self);
    String program(prRawStringView(&self.executable));
    if (!detach) {
        session.attached = prEnvironmentProcessId();
        session.attachedStarted = self.started;
    }
    prProcessInfoReset(&self);
    // The session's directory holds the record of the application's endpoint, and its token.
    bool made = prFileDirectoryCreate(services.files, session.directory, PrFileDirectoryMode_Private);
    if (!made || !sessionWrite(services.files, session)) {
        printError("prax: cannot make the session's directory {}\n", session.directory);
        return 1;
    }

    // The supervisor is this program, detached, whose output is the session's log.
    const PrStringView supervise[] = {"supervise", session.directory};
    PrProcessDesc desc{.program = program, .arguments = supervise, .argumentCount = 2, .directory = cwd};
    uint32_t supervisor = 0;
    PrStatus launched = prProcessLaunchDetached(services.launcher, &desc, sessionLog(session), &supervisor);
    if (launched != PrStatus_Ok) {
        printError("prax: cannot start the supervisor ({})\n", prStatusName(launched));
        return 1;
    }

    // The session is ready once the application's host has written where it listens.
    PrClockTime end = prClockNow(services.clock) + wait;
    for (;;) {
        sessionRead(services.files, session.directory, &session);
        SessionState state = sessionState(services.launcher, session);
        if (state == SessionState_Ended || state == SessionState_Lost) {
            printLog(services.files, session, 0);
            printError("prax: {} ended before it listened ({})\n", session.id, stateText(session, state));
            return 1;
        }
        if (!sessionEndpointRecord(services.files, session).isEmpty())
            break;
        if (prClockNow(services.clock) > end) {
            printError("prax: {} runs, but its host does not listen; is PR_AUTOMATION honored, and does it pass a "
                "network to its host?\n", session.id);
            return 1;
        }
        prThreadSleep(kPoll);
    }
    print("{} runs {} as process {}; its log is {}\n", session.id, session.name, session.pid, sessionLog(session));
    if (detach)
        return 0;
    return followLog(services, &session);
}

// Runs a session's application, as `run` started this program to: it keeps the application's output, which goes to this
// program's output, the session's log, and records the application's id and how it ended.
int commandSupervise(Services& services, PrStringView directory) {
    Session session;
    if (!sessionRead(services.files, directory, &session))
        return 1;
    String automation = format("PR_AUTOMATION_DIRECTORY={}", directory);
    String id = format("PR_AUTOMATION_SESSION={}", session.id);
    const PrStringView environment[] = {"PR_AUTOMATION=1", automation, id};
    Array<PrStringView> arguments;
    for (const String& argument : session.arguments)
        arguments.push(argument);
    struct Supervised {
        PrMutex mutex;
        PrCondition changed;
    } supervised;
    prMutexInit(&supervised.mutex);
    prConditionInit(&supervised.changed);
    PrProcessDesc desc{
        .program = session.binary,
        .arguments = arguments.data(),
        .argumentCount = arguments.count(),
        .environment = environment,
        .environmentCount = 3,
        .errors = PrProcessErrors_Pipe,
        .wake = [](void* PR_NULLABLE context) {
            Supervised& s = *static_cast<Supervised*>(context);
            prMutexLock(&s.mutex);
            prConditionSignal(&s.changed);
            prMutexUnlock(&s.mutex);
        },
        .wakeContext = &supervised,
        .receive = [](void* PR_NULLABLE, PrProcess*, PrProcessStream, PrByteView bytes) {
            prStdioStreamWrite(PrStdioStream_Output, bytes);
        },
    };
    session.supervisor = prEnvironmentProcessId();
    PrProcess* process = nullptr;
    PrStatus status = prProcessLaunch(services.launcher, &desc, &process);
    if (status != PrStatus_Ok) {
        print("prax: cannot start {} ({})\n", session.binary, prStatusName(status));
        session.ended = true;
        session.code = 127;
        sessionWrite(services.files, session);
        return 1;
    }
    prProcessCloseInput(process);
    session.pid = prProcessId(process);
    PrProcessInfo info{};
    prProcessLauncherInfo(services.launcher, session.pid, PrProcessInfoFlag_Started, &info);
    session.started = info.started;
    prProcessInfoReset(&info);
    sessionWrite(services.files, session);

    // An application that lives as long as a `prax run` in the foreground ends once that program is gone, which the
    // supervisor looks for each second. Once the application exits, its output ends, unless a process that it started
    // still holds the pipes, which the supervisor waits for a little only.
    PrProcessState state = prProcessState(process);
    PrClockTime exited{};
    prMutexLock(&supervised.mutex);
    while (!(state = prProcessState(process)).exited || !state.outputEnded) {
        if (state.exited && prClockTimeIsNone(exited))
            exited = prClockNow(services.clock);
        if (!prClockTimeIsNone(exited) && prClockElapsed(services.clock, exited) > kDrainWait)
            break;
        prConditionWaitFor(&supervised.changed, &supervised.mutex, !prClockTimeIsNone(exited) ? kPoll : 1000);
        if (session.attached != 0 && !state.exited &&
                !processRuns(services.launcher, session.attached, session.attachedStarted)) {
            print("prax: the prax run that {} lived for ended, so it ends\n", session.name);
            prProcessKill(process);
            session.attached = 0;
        }
    }
    prMutexUnlock(&supervised.mutex);
    prProcessDestroy(process);
    prConditionReset(&supervised.changed);
    prMutexReset(&supervised.mutex);
    session.ended = true;
    session.signaled = state.signaled;
    session.code = state.code;
    sessionWrite(services.files, session);
    print("prax: {} {}\n", session.name, stateText(session, SessionState_Ended));
    return 0;
}

int commandPs(Services& services, Span<const PrStringView> arguments) {
    bool json = arguments.count() == 1 && arguments[0] == "--json";
    if (arguments.count() > (json ? 1u : 0u)) {
        printError("{}", kUsage);
        return 2;
    }
    Array<Session> sessions = sessionsOf(services.files, currentWorkspace(services.files));
    PrJsonWriter* writer = prJsonWriterCreate();
    prJsonWriterBeginArray(writer);
    for (const Session& session : sessions) {
        SessionState state = sessionState(services.launcher, session);
        if (json) {
            prJsonWriterBeginObject(writer);
            prJsonWriterKey(writer, "id");
            prJsonWriterString(writer, session.id);
            prJsonWriterKey(writer, "name");
            prJsonWriterString(writer, session.name);
            prJsonWriterKey(writer, "pid");
            prJsonWriterNumber(writer, session.pid);
            prJsonWriterKey(writer, "state");
            prJsonWriterString(writer, stateText(session, state));
            prJsonWriterKey(writer, "log");
            prJsonWriterString(writer, sessionLog(session));
            prJsonWriterEndObject(writer);
        } else {
            uint64_t age = uint64_t(prTimeSystemMilliseconds(session.created, prClockSystemNow(services.clock)) / 1000);
            print("{:<28} {:<16} {:>7}  {:<20} {}s ago\n", session.id, session.name, session.pid,
                stateText(session, state), age);
        }
    }
    prJsonWriterEndArray(writer);
    if (json)
        print("{}\n", prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
    return 0;
}

int commandStop(Services& services, Span<const PrStringView> arguments) {
    Session session;
    if (arguments.count() != 1) {
        printError("{}", kUsage);
        return 2;
    }
    if (!resolve(services, arguments[0], false, &session))
        return 1;
    if (!stopSession(services, &session)) {
        printError("prax: {} did not stop\n", session.id);
        return 1;
    }
    print("{} {}\n", session.id, stateText(session, sessionState(services.launcher, session)));
    return 0;
}

int commandTools(Services& services, Span<const PrStringView> arguments) {
    bool json = arguments.count() == 2 && arguments[1] == "--json";
    if (arguments.count() != (json ? 2u : 1u)) {
        printError("{}", kUsage);
        return 2;
    }
    Session session;
    if (!resolve(services, arguments[0], false, &session))
        return 1;
    Connection connection;
    String text;
    if (!connect(services, session, &connection, &text) || !request(connection, "tools/list", "", kCallWait, &text)) {
        disconnect(connection);
        printError("prax: {}\n", text);
        return 1;
    }
    disconnect(connection);
    PrJson* document = prJsonCreate();
    String error;
    PrJsonValueIndex result = resultOf(document, text, &error);
    PrJsonValueIndex tools = prJsonMember(document, result, "tools");
    int status = 0;
    if (result == kPrJsonMissing) {
        printError("prax: {}\n", error);
        status = 1;
    } else if (json) {
        PrJsonWriter* writer = prJsonWriterCreate();
        prJsonWriterValue(writer, document, tools);
        print("{}\n", prJsonWriterText(writer));
        prJsonWriterDestroy(writer);
    } else {
        for (uint32_t i = 0; i < prJsonCount(document, tools); ++i) {
            PrJsonValueIndex tool = prJsonElement(document, tools, i);
            PrStringView description = prJsonString(document, prJsonMember(document, tool, "description"));
            print("{:<28} {}\n", prJsonString(document, prJsonMember(document, tool, "name")), description);
        }
    }
    prJsonDestroy(document);
    return status;
}

// Writes the pairs and the object of a call's arguments as one JSON object. A pair whose parameter `schema` says is a
// string takes its text as it is; `schema` is the document of the tools' list, and `properties` the tool's parameters
// in it, or kPrJsonMissing for none. Returns false, saying why, if an argument does not read.
bool writeArguments(Span<const PrStringView> pairs, PrStringView object, const PrJson* schema,
        PrJsonValueIndex properties, PrJsonWriter* writer, String* error) {
    prJsonWriterBeginObject(writer);
    PrJson* given = prJsonCreate();
    bool read = true;
    if (object.size != 0) {
        read = prJsonParse(given, object, nullptr) && prJsonKind(given, 0) == PrJsonKind_Object;
        if (!read)
            *error = "--json takes a JSON object";
        for (PrJsonValueIndex key = read ? prJsonFirst(given, 0) : kPrJsonMissing; key != kPrJsonMissing;
                key = prJsonAfter(given, 0, key)) {
            prJsonWriterKey(writer, prJsonString(given, key));
            prJsonWriterValue(writer, given, key + 1);
        }
    }
    for (PrStringView pair : pairs) {
        size_t equals = prStringFindByte(pair, '=');
        if (equals == 0 || equals >= pair.size) {
            *error = format("{} is not key=value", pair);
            read = false;
            break;
        }
        PrStringView key = prStringSlice(pair, 0, equals);
        PrStringView value = prStringSlice(pair, equals + 1, pair.size - equals - 1);
        prJsonWriterKey(writer, key);
        PrJsonValueIndex type = prJsonMember(schema, prJsonMember(schema, properties, key), "type");
        bool text = prJsonKind(schema, type) == PrJsonKind_String && prJsonString(schema, type) == "string";
        PrJson* parsed = prJsonCreate();
        if (!text && value.size != 0 && prJsonParse(parsed, value, nullptr))
            prJsonWriterValue(writer, parsed, 0);
        else
            prJsonWriterString(writer, value);
        prJsonDestroy(parsed);
    }
    prJsonDestroy(given);
    prJsonWriterEndObject(writer);
    return read;
}

// Writes the image of a result, base64 in `data`, to `out` on `fs`, or to the next free file of the session, and
// returns its path, or empty if it cannot.
String writeImage(PrFileSystem* fs, const Session& session, PrStringView tool, PrStringView data, PrStringView out) {
    String path(out);
    for (uint32_t n = 1; path.isEmpty(); ++n) {
        String candidate = format("{}/{}-{}.png", session.directory, tool, n);
        PrFileInfo info{};
        if (!prFileInfo(fs, candidate, &info))
            path = candidate;
    }
    Array<char> bytes(uint32_t(prBase64DecodedCapacity(data.size)));
    size_t size = 0;
    if (!prBase64Decode(data, bytes.data(), bytes.count(), &size) ||
            !prFileWrite(fs, path, PrByteView{reinterpret_cast<const uint8_t*>(bytes.data()), size}))
        return String();
    return path;
}

int commandCall(Services& services, Span<const PrStringView> arguments) {
    if (arguments.count() < 2) {
        printError("{}", kUsage);
        return 2;
    }
    Array<PrStringView> pairs;
    PrStringView object{};
    PrStringView out{};
    bool raw = false;
    for (uint32_t i = 2; i < arguments.count(); ++i) {
        if ((arguments[i] == "--json" || arguments[i] == "--out") && i + 1 < arguments.count()) {
            (arguments[i] == "--json" ? object : out) = arguments[i + 1];
            ++i;
        } else if (arguments[i] == "--raw") {
            raw = true;
        } else {
            pairs.push(arguments[i]);
        }
    }
    PrStringView tool = arguments[1];
    Session session;
    if (!resolve(services, arguments[0], false, &session))
        return 1;
    Connection connection;
    String text;
    if (!connect(services, session, &connection, &text)) {
        disconnect(connection);
        printError("prax: {}\n", text);
        return 1;
    }
    // The pairs read by the tool's parameters, which the tools' list gives.
    PrJson* schema = prJsonCreate();
    PrJsonValueIndex properties = kPrJsonMissing;
    if (pairs.count() != 0 && request(connection, "tools/list", "", kCallWait, &text)) {
        String ignored;
        PrJsonValueIndex tools = prJsonMember(schema, resultOf(schema, text, &ignored), "tools");
        for (uint32_t i = 0; i < prJsonCount(schema, tools); ++i) {
            PrJsonValueIndex entry = prJsonElement(schema, tools, i);
            if (prJsonString(schema, prJsonMember(schema, entry, "name")) == tool)
                properties = prJsonMember(schema, prJsonMember(schema, entry, "inputSchema"), "properties");
        }
    }
    PrJsonWriter* writer = prJsonWriterCreate();
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "name");
    prJsonWriterString(writer, tool);
    prJsonWriterKey(writer, "arguments");
    String error;
    bool read = writeArguments(pairs.span(), object, schema, properties, writer, &error);
    prJsonWriterEndObject(writer);
    String params(prJsonWriterText(writer));
    prJsonWriterDestroy(writer);
    prJsonDestroy(schema);
    if (!read) {
        disconnect(connection);
        printError("prax: {}\n", error);
        return 2;
    }
    if (!request(connection, "tools/call", params, kCallWait, &text)) {
        disconnect(connection);
        printError("prax: {}\n", text);
        return 1;
    }
    disconnect(connection);
    if (raw) {
        print("{}\n", text);
        return 0;
    }
    PrJson* document = prJsonCreate();
    PrJsonValueIndex result = resultOf(document, text, &error);
    int status = 0;
    if (result == kPrJsonMissing) {
        printError("prax: {}\n", error);
        status = 1;
    } else {
        bool failed = prJsonKind(document, prJsonMember(document, result, "isError")) == PrJsonKind_True;
        PrJsonValueIndex content = prJsonMember(document, result, "content");
        PrJsonValueIndex structured = prJsonMember(document, result, "structuredContent");
        for (uint32_t i = 0; i < prJsonCount(document, content); ++i) {
            PrJsonValueIndex item = prJsonElement(document, content, i);
            PrStringView type = prJsonString(document, prJsonMember(document, item, "type"));
            if (type == "image") {
                PrStringView data = prJsonString(document, prJsonMember(document, item, "data"));
                String path = writeImage(services.files, session, tool, data, out);
                if (path.isEmpty()) {
                    printError("prax: cannot write the image\n");
                    status = 1;
                } else {
                    print("{}\n", path);
                }
            } else if (type == "text" && (structured == kPrJsonMissing || failed)) {
                PrStringView body = prJsonString(document, prJsonMember(document, item, "text"));
                if (failed)
                    printError("{}\n", body);
                else
                    print("{}\n", body);
            }
        }
        if (structured != kPrJsonMissing && !failed) {
            PrJsonWriter* structuredWriter = prJsonWriterCreate();
            prJsonWriterValue(structuredWriter, document, structured);
            print("{}\n", prJsonWriterText(structuredWriter));
            prJsonWriterDestroy(structuredWriter);
        }
        if (failed)
            status = 1;
    }
    prJsonDestroy(document);
    return status;
}

int commandLogs(Services& services, Span<const PrStringView> arguments) {
    bool follow = arguments.count() == 2 && arguments[1] == "--follow";
    if (arguments.count() != (follow ? 2u : 1u)) {
        printError("{}", kUsage);
        return 2;
    }
    Session session;
    if (!resolve(services, arguments[0], true, &session))
        return 1;
    if (follow)
        return followLog(services, &session);
    printLog(services.files, session, 0);
    return 0;
}

// The bridge of `mcp`: the messages on their way, whose answers the loop writes to the output, a line each.
struct Bridge {
    Connection connection;
    PrMutex mutex;
    PrCondition idle;
    uint32_t pending = 0;
};

// A message that the bridge forwards, on the loop.
struct Forwarding {
    Bridge* bridge;
    String message;
    String id;                      // the request's id as JSON, or empty for a notification
};

void writeLine(PrStringView message) {
    writeOut(message);
    writeOut("\n");
}

void forwardOnLoop(void* PR_NULLABLE context) {
    Forwarding* f = static_cast<Forwarding*>(context);
    PrMcpClientSendDesc desc{
        .message = f->message,
        .received = [](void* PR_NULLABLE, PrStringView message) { writeLine(message); },
        .done = [](void* PR_NULLABLE context, PrStatus status, PrStringView text) {
            Forwarding* f = static_cast<Forwarding*>(context);
            if (status == PrStatus_Ok && text.size != 0) {
                writeLine(text);
            } else if (status != PrStatus_Ok && !f->id.isEmpty()) {
                // The client hears of a failure of the transport as an error of its request.
                PrJsonWriter* writer = prJsonWriterCreate();
                prJsonWriterBeginObject(writer);
                prJsonWriterKey(writer, "jsonrpc");
                prJsonWriterString(writer, "2.0");
                prJsonWriterKey(writer, "id");
                prJsonWriterRaw(writer, f->id);
                prJsonWriterKey(writer, "error");
                prJsonWriterBeginObject(writer);
                prJsonWriterKey(writer, "code");
                prJsonWriterNumber(writer, -32603);
                prJsonWriterKey(writer, "message");
                prJsonWriterString(writer, text.size != 0 ? text : prStatusName(status));
                prJsonWriterEndObject(writer);
                prJsonWriterEndObject(writer);
                writeLine(prJsonWriterText(writer));
                prJsonWriterDestroy(writer);
            }
            Bridge* bridge = f->bridge;
            destroy(f);
            prMutexLock(&bridge->mutex);
            --bridge->pending;
            prConditionSignal(&bridge->idle);
            prMutexUnlock(&bridge->mutex);
        },
        .context = f,
    };
    PrMcpClientSend* send = nullptr;
    if (prMcpClientSend(f->bridge->connection.client, &desc, &send) != PrStatus_Ok)
        desc.done(f, PrStatus_InvalidData, "the message is not a JSON-RPC request or notification");
}

int commandMcp(Services& services, Span<const PrStringView> arguments) {
    if (arguments.count() != 1) {
        printError("{}", kUsage);
        return 2;
    }
    Session session;
    if (!resolve(services, arguments[0], false, &session))
        return 1;
    Bridge bridge;
    String error;
    if (!connect(services, session, &bridge.connection, &error)) {
        printError("prax: {}\n", error);
        return 1;
    }
    prMutexInit(&bridge.mutex);
    prConditionInit(&bridge.idle);
    // Each line of the input is a message, which goes as it is, with its own id.
    String buffered;
    char chunk[4096];
    for (size_t got; (got = prStdioStreamRead(PrStdioStream_Input, chunk, sizeof(chunk))) != 0;) {
        buffered.append(PrStringView{chunk, got});
        for (size_t end; (end = prStringFindByte(buffered, '\n')) < buffered.count();) {
            PrStringView line = prStringTrim(prStringSlice(buffered, 0, end));
            if (line.size != 0) {
                Forwarding* f = create<Forwarding>(Forwarding{&bridge, String(line), String()});
                PrJson* document = prJsonCreate();
                if (prJsonParse(document, line, nullptr)) {
                    PrJsonValueIndex id = prJsonMember(document, 0, "id");
                    if (id != kPrJsonMissing) {
                        PrJsonWriter* writer = prJsonWriterCreate();
                        prJsonWriterValue(writer, document, id);
                        f->id = prJsonWriterText(writer);
                        prJsonWriterDestroy(writer);
                    }
                }
                prJsonDestroy(document);
                prMutexLock(&bridge.mutex);
                ++bridge.pending;
                prMutexUnlock(&bridge.mutex);
                prNetPost(bridge.connection.net, forwardOnLoop, f);
            }
            buffered = String(prStringSlice(buffered, end + 1, buffered.count() - end - 1));
        }
    }
    // The input ended: the answers still on their way are written before the bridge ends.
    prMutexLock(&bridge.mutex);
    while (bridge.pending != 0)
        prConditionWait(&bridge.idle, &bridge.mutex);
    prMutexUnlock(&bridge.mutex);
    disconnect(bridge.connection);
    prConditionReset(&bridge.idle);
    prMutexReset(&bridge.mutex);
    return 0;
}

} // namespace

} // namespace prax

using namespace prax;

int main(int argc, char** argv) {
    prCrashHandler();
    if (argc < 2) {
        printError("{}", kUsage);
        return 2;
    }
    PrStringView command = argv[1];
    Array<PrStringView> arguments;
    for (int i = 2; i < argc; ++i)
        arguments.push(argv[i]);
    PrFileSystem* files = prFileSystemCreate(PrFileBackend_Default);
    if (files == nullptr) {
        printError("prax: the build has no file system\n");
        return 1;
    }
    Services services{
        .clock = prClockCreate(PrClockBackend_Default),
        .launcher = prProcessLauncherCreate(PrProcessBackend_Default),
        .files = files,
    };
    int status = 2;
    if (command == "run")
        status = commandRun(services, arguments.span());
    else if (command == "supervise" && arguments.count() == 1)
        status = commandSupervise(services, arguments[0]);
    else if (command == "ps")
        status = commandPs(services, arguments.span());
    else if (command == "stop")
        status = commandStop(services, arguments.span());
    else if (command == "tools")
        status = commandTools(services, arguments.span());
    else if (command == "call")
        status = commandCall(services, arguments.span());
    else if (command == "logs")
        status = commandLogs(services, arguments.span());
    else if (command == "mcp")
        status = commandMcp(services, arguments.span());
    else
        printError("{}", kUsage);
    prProcessLauncherDestroy(services.launcher);
    prClockDestroy(services.clock);
    prFileSystemDestroy(files);
    return status;
}
