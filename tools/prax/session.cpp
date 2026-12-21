// The sessions of the prax CLI: their records, their workspace, and what has become of them (session.h).

#include "tools/prax/session.h"

#include "pr/blob.h"
#include "pr/file.h"
#include "pr/file_path.h"
#include "pr/format.h"
#include "pr/json.h"
#include "pr/random.h"
#include "pr/raw_string.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

namespace prax {

namespace {

// The most that the application's start time, as the system reports it at two times, may differ by, in milliseconds.
constexpr double kStartedTolerance = 1000;

String fileText(PrFileSystem* fs, PrStringView path) {
    String text;
    if (const PrBlob* blob = prFileOpen(fs, path)) {
        PrByteView bytes = prBlobBytes(blob);
        text = String(PrStringView{reinterpret_cast<const char*>(bytes.data), bytes.size});
        prBlobRelease(blob);
    }
    return text;
}

PrStringView stringAt(const PrJson* document, PrJsonValueIndex object, PrStringView key) {
    PrJsonValueIndex value = prJsonMember(document, object, key);
    if (value == kPrJsonMissing || prJsonKind(document, value) != PrJsonKind_String)
        return "";
    return prJsonString(document, value);
}

double numberAt(const PrJson* document, PrJsonValueIndex object, PrStringView key) {
    PrJsonValueIndex value = prJsonMember(document, object, key);
    return value != kPrJsonMissing ? prJsonNumber(document, value, 0) : 0;
}

// Returns the time at `key` of `object`, which a record holds in milliseconds since the Unix epoch, or zero ticks for
// none.
PrTimeSystem timeAt(const PrJson* document, PrJsonValueIndex object, PrStringView key) {
    PrJsonValueIndex value = prJsonMember(document, object, key);
    if (value == kPrJsonMissing)
        return PrTimeSystem{};
    return prTimeSystemFromUnixMilliseconds(prJsonNumber(document, value, 0));
}

// Writes `time` in milliseconds since the Unix epoch, for timeAt, unless it is zero ticks.
void writeTime(PrJsonWriter* writer, PrStringView key, PrTimeSystem time) {
    if (time.ticks == 0)
        return;
    prJsonWriterKey(writer, key);
    prJsonWriterNumber(writer, prTimeSystemToUnixMilliseconds(time));
}

// The entries of a directory that a callback of prFileDirectoryEachEntry gathers.
struct Entries {
    Array<String> names;
    bool directories = false;       // gather directories, or else regular files
};

void gather(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    Entries& entries = *static_cast<Entries*>(context);
    PrFileKind wanted = entries.directories ? PrFileKind_Directory : PrFileKind_Regular;
    if (entry->info.kind == wanted)
        entries.names.push(String(entry->name));
}

} // namespace

String sessionsRoot(PrFileSystem* fs) {
    PrRawString temporary = prFileLocationPath(fs, PrFileLocation_Temporary);
    String root = format("{}/prax/sessions", prRawStringView(&temporary));
    prRawStringReset(&temporary);
    return root;
}

String workspaceOf(PrFileSystem* fs, PrStringView directory) {
    String at(directory);
    for (;;) {
        PrFileInfo info{};
        if (prFileInfo(fs, format("{}/.git", at), &info))
            return at;
        PrStringView parent = prFilePathParent(at);
        if (parent.size == 0 || parent.size >= at.count())
            return String(directory);
        at = String(parent);
    }
}

String sessionNewId(PrStringView name) {
    uint8_t bytes[3];
    prRandomBytes(bytes, sizeof(bytes));
    return format("{}-{:02x}{:02x}{:02x}", name, bytes[0], bytes[1], bytes[2]);
}

bool sessionRead(PrFileSystem* fs, PrStringView directory, Session* out) {
    // `directory` may be the view of the record that this reads over, as when a caller reads its session again.
    String at(directory);
    String text = fileText(fs, format("{}/session.json", at));
    PrJson* document = prJsonCreate();
    bool parsed = !text.isEmpty() && prJsonParse(document, text, nullptr) &&
        prJsonKind(document, 0) == PrJsonKind_Object;
    if (parsed) {
        Session& s = *out;
        s = Session{};
        s.id = stringAt(document, 0, "id");
        s.name = stringAt(document, 0, "name");
        s.workspace = stringAt(document, 0, "workspace");
        s.directory = move(at);
        s.binary = stringAt(document, 0, "binary");
        PrJsonValueIndex arguments = prJsonMember(document, 0, "arguments");
        for (uint32_t i = 0; i < prJsonCount(document, arguments); ++i)
            s.arguments.push(String(prJsonString(document, prJsonElement(document, arguments, i))));
        s.created = timeAt(document, 0, "created");
        s.supervisor = uint32_t(numberAt(document, 0, "supervisor"));
        s.attached = uint32_t(numberAt(document, 0, "attached"));
        s.attachedStarted = timeAt(document, 0, "attachedStarted");
        s.pid = uint32_t(numberAt(document, 0, "pid"));
        s.started = timeAt(document, 0, "started");
        PrJsonValueIndex ended = prJsonMember(document, 0, "exit");
        s.ended = ended != kPrJsonMissing && prJsonKind(document, ended) == PrJsonKind_Object;
        if (s.ended) {
            s.code = int32_t(numberAt(document, ended, "code"));
            s.signaled = prJsonKind(document, prJsonMember(document, ended, "signaled")) == PrJsonKind_True;
        }
        parsed = !s.id.isEmpty();
    }
    prJsonDestroy(document);
    return parsed;
}

bool sessionWrite(PrFileSystem* fs, const Session& session) {
    PrJsonWriter* writer = prJsonWriterCreate();
    prJsonWriterSetIndent(writer, "  ");
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "id");
    prJsonWriterString(writer, session.id);
    prJsonWriterKey(writer, "name");
    prJsonWriterString(writer, session.name);
    prJsonWriterKey(writer, "workspace");
    prJsonWriterString(writer, session.workspace);
    prJsonWriterKey(writer, "binary");
    prJsonWriterString(writer, session.binary);
    prJsonWriterKey(writer, "arguments");
    prJsonWriterBeginArray(writer);
    for (const String& argument : session.arguments)
        prJsonWriterString(writer, argument);
    prJsonWriterEndArray(writer);
    writeTime(writer, "created", session.created);
    prJsonWriterKey(writer, "supervisor");
    prJsonWriterNumber(writer, session.supervisor);
    if (session.attached != 0) {
        prJsonWriterKey(writer, "attached");
        prJsonWriterNumber(writer, session.attached);
        writeTime(writer, "attachedStarted", session.attachedStarted);
    }
    prJsonWriterKey(writer, "pid");
    prJsonWriterNumber(writer, session.pid);
    writeTime(writer, "started", session.started);
    if (session.ended) {
        prJsonWriterKey(writer, "exit");
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, "code");
        prJsonWriterNumber(writer, session.code);
        prJsonWriterKey(writer, "signaled");
        prJsonWriterBool(writer, session.signaled);
        prJsonWriterEndObject(writer);
    }
    prJsonWriterEndObject(writer);
    PrStringView text = prJsonWriterText(writer);
    bool written = prFileWrite(fs, format("{}/session.json", session.directory), prStringBytes(text));
    prJsonWriterDestroy(writer);
    return written;
}

Array<Session> sessionsOf(PrFileSystem* fs, PrStringView workspace) {
    Entries entries{.directories = true};
    String root = sessionsRoot(fs);
    prFileDirectoryEachEntry(fs, root, gather, &entries);
    Array<Session> sessions;
    for (const String& name : entries.names) {
        Session session;
        if (sessionRead(fs, format("{}/{}", root, name), &session) && session.workspace == workspace)
            sessions.push(move(session));
    }
    sortItems(sessions.span(), [](const Session& a, const Session& b) { return a.created.ticks > b.created.ticks; });
    return sessions;
}

SessionState sessionState(PrProcessLauncher* launcher, const Session& session) {
    if (session.ended)
        return SessionState_Ended;
    // Before the application starts, the supervisor must still run.
    if (session.pid == 0) {
        if (session.supervisor == 0)
            return SessionState_Starting;
        return processRuns(launcher, session.supervisor, PrTimeSystem{}) ? SessionState_Starting : SessionState_Lost;
    }
    if (processRuns(launcher, session.pid, session.started))
        return SessionState_Running;
    // The supervisor records the application's end once it sees it: until it has, or is gone too, the session ends.
    if (session.supervisor != 0 && processRuns(launcher, session.supervisor, PrTimeSystem{}))
        return SessionState_Running;
    return SessionState_Lost;
}

String sessionLog(const Session& session) {
    return format("{}/output.log", session.directory);
}

String sessionEndpointRecord(PrFileSystem* fs, const Session& session) {
    Entries entries;
    prFileDirectoryEachEntry(fs, session.directory, gather, &entries);
    for (const String& name : entries.names) {
        if (prStringEndsWith(name, ".json") && name != "session.json")
            return format("{}/{}", session.directory, name);
    }
    return String();
}

bool processRuns(PrProcessLauncher* launcher, uint32_t id, PrTimeSystem started) {
    PrProcessInfo info{};
    PrStatus status = prProcessLauncherInfo(launcher, id, PrProcessInfoFlag_Started, &info);
    PrTimeSystem reported = info.started;
    prProcessInfoReset(&info);
    if (status == PrStatus_NotFound)
        return false;
    // Another process that took the id after this one ended started later.
    return status != PrStatus_Ok || reported.ticks == 0 || started.ticks == 0 ||
        prF64Abs(prTimeSystemMilliseconds(started, reported)) <= kStartedTolerance;
}

bool sessionResolve(PrProcessLauncher* launcher, PrFileSystem* fs, PrStringView workspace, PrStringView name,
        bool includeEnded, Session* out) {
    Array<Session> sessions = sessionsOf(fs, workspace);
    for (Session& session : sessions) {
        if (session.id == name) {
            *out = move(session);
            return true;
        }
    }
    for (Session& session : sessions) {
        SessionState state = sessionState(launcher, session);
        if (session.name == name && (state == SessionState_Running || state == SessionState_Starting)) {
            *out = move(session);
            return true;
        }
    }
    for (Session& session : sessions) {
        if (includeEnded && session.name == name) {
            *out = move(session);
            return true;
        }
    }
    return false;
}

} // namespace prax
