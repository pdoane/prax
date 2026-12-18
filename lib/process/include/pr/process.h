// Processes: programs that the program starts, and the pipes or pseudoterminal that carry their standard streams.
//
// A launcher starts processes through a backend, which decides where they run and how. The backend serves each
// process's pipes or pseudoterminal, so writing never blocks the caller, and output can be read as it arrives.
//
// One thread uses a process at a time, with these exceptions. The wake and receive functions run on a thread of the
// backend. prProcessWrite and prProcessState are safe on any thread while the process lives, so a receive function can
// reply to what it receives.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/time.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A source of processes. Each backend provides its own constructor.
typedef struct PrProcessLauncher PrProcessLauncher;

// A program that a launcher started.
typedef struct PrProcess PrProcess;

// What a process's standard streams are.
enum {
    PrProcessStreams_Pipes,     // a pipe each for standard input and output, and standard error as `errors` says

    // One pseudoterminal for all three streams, so the process runs as it would in a terminal. Everything it writes,
    // control sequences included, is read as PrProcessStream_Output. The output ends once the process has exited and
    // its output has been read, even if a background job it started still holds the terminal open.
    PrProcessStreams_Terminal,
};
typedef uint8_t PrProcessStreams;

// What a process's standard error goes to, if its standard streams are pipes.
enum {
    PrProcessErrors_Pipe,       // a pipe that prProcessRead reads as PrProcessStream_Error
    PrProcessErrors_Inherit,    // the standard error of the program that started it
    PrProcessErrors_Discard,
};
typedef uint8_t PrProcessErrors;

// A stream that a process writes.
enum {
    PrProcessStream_Output,
    PrProcessStream_Error,
};
typedef uint8_t PrProcessStream;

// Called on a thread of the backend when output arrives after the caller has read everything before it, when the
// process's output ends, and when the process exits. Output passed to a receive function does not call the wake
// function. It must not call into the process. It usually wakes the thread that reads the process, for example with
// prAppWake.
typedef void (*PrProcessWakeFn)(void* PR_NULLABLE context);

// Called on a thread of the backend with the bytes of `stream` as they arrive, instead of holding them for
// prProcessRead. Calls are in order and never overlap. The bytes are valid only during the call. The backend reads no
// more output while the function runs, so a slow receiver makes the program wait, as an unread pipe does. The function
// may write to `process` and read its state, but must not destroy it.
typedef void (*PrProcessReceiveFn)(void* PR_NULLABLE context, PrProcess* process, PrProcessStream stream, PrByteView bytes);

// What to start.
typedef struct PrProcessDesc {
    // The program, as a path or as a name that the directories of the PATH environment variable are searched for, and
    // the arguments that follow its name.
    PrStringView program;
    const PrStringView* PR_NULLABLE arguments;
    uint32_t argumentCount;

    PrStringView directory;     // the process's working directory, or the null view for the launcher's

    // Environment variables to set, each as NAME=value. Each replaces the launcher's variable of the same name, and the
    // process inherits the launcher's other variables, except those that `removed` names.
    const PrStringView* PR_NULLABLE environment;
    uint32_t environmentCount;

    // Names of the launcher's variables that the process does not inherit. A name that ends in `*` is a prefix, which
    // removes every variable whose name starts with the rest. Names compare as the platform compares them, so without
    // case on Windows. A variable that `environment` sets is set regardless.
    const PrStringView* PR_NULLABLE removed;
    uint32_t removedCount;

    PrProcessStreams streams;
    PrProcessErrors errors;
    PrUVec2 terminalExtent;      // columns and rows, each at least one, for PrProcessStreams_Terminal
    PrUVec2 terminalPixelExtent; // size of the columns and rows in pixels, or zero if unknown

    PrProcessWakeFn PR_NULLABLE wake;
    void* PR_NULLABLE wakeContext;

    // Takes the output as it arrives. If null, the output is held for prProcessRead.
    PrProcessReceiveFn PR_NULLABLE receive;
    void* PR_NULLABLE receiveContext;
} PrProcessDesc;

// What has become of a process so far.
typedef struct PrProcessState {
    bool outputEnded;           // the process's output ended, and every byte of it was read or received
    bool exited;
    bool signaled;              // the process was ended by a signal, whose number `code` holds, rather than exiting
    int32_t code;               // the status that the process exited with, once `exited` is true
} PrProcessState;

// What the system reports of a running process. A string that the backend cannot read, or that is not UTF-8, is the
// null string. prProcessInfoReset frees the strings.
typedef struct PrProcessInfo {
    uint32_t id;                        // the system's id of the process
    uint32_t argumentCount;
    PrRawString* PR_NULLABLE arguments; // the arguments that the process started with, its name first
    PrRawString executable;             // the path of the program's file
    PrRawString directory;              // the working directory

    // When the process started, or zero ticks if it was not read. The system's id and this time together name one
    // process, as the system reuses an id once its process ends.
    PrTimeSystem started;
} PrProcessInfo;

// The parts of PrProcessInfo that a call reads, beyond the id, which it always reads. A part that is not read is the
// null string, or no arguments. The arguments cost the most to read.
enum {
    PrProcessInfoFlag_Executable = 1 << 0,
    PrProcessInfoFlag_Arguments = 1 << 1,
    PrProcessInfoFlag_Directory = 1 << 2,
    PrProcessInfoFlag_Started = 1 << 3,
    PrProcessInfoFlag_All = PrProcessInfoFlag_Executable | PrProcessInfoFlag_Arguments | PrProcessInfoFlag_Directory |
        PrProcessInfoFlag_Started,
};
typedef uint8_t PrProcessInfoFlags;

// Frees a launcher. The processes that it started must be destroyed first.
void prProcessLauncherDestroy(PrProcessLauncher* PR_NULLABLE launcher);

// Starts the program that `desc` names and writes its process to `*out`. Returns NotFound if the program cannot be
// found or started, Io if the backend cannot make its pipes or terminal, InvalidData if a string of `desc` holds a NUL
// or does not convert to the system's, and NotSupported if the launcher cannot start programs, or cannot start them on
// a terminal. On failure, `*out` is null.
PrStatus prProcessLaunch(PrProcessLauncher* launcher, const PrProcessDesc* desc, PrProcess* PR_NULLABLE* PR_NONNULL out);

// Starts the program that `desc` names detached, so that it runs on after this program ends: apart from this program's
// session and terminal, with its standard input on the null device, and its standard output and error appended to the
// file at `outputPath`, which is made if it does not exist, for the user alone. Nothing of it stays with this program,
// which neither waits for it nor ends it. The program, arguments, directory and environment of `desc` apply. Its
// streams, errors, terminal extents and functions do not. Writes the system's id of the process to `*id`. Returns the
// errors that prProcessLaunch does, and Io if the file cannot be opened. On failure, `*id` is zero, and the file is
// left as it was: one that the launch made is removed.
PrStatus prProcessLaunchDetached(PrProcessLauncher* launcher, const PrProcessDesc* desc, PrStringView outputPath,
    uint32_t* id);

// Ends the process if it is still running, as prProcessKill does, waits for it to exit, and frees it. The wake function
// is not called after this returns.
void prProcessDestroy(PrProcess* PR_NULLABLE process);

// Queues a copy of `bytes` for the process's standard input, after what was written before. A write after
// prProcessCloseInput, or once the process stops reading its input, is dropped. Safe on any thread while the process
// lives. Writes from different threads queue in the order they are made.
void prProcessWrite(PrProcess* process, PrByteView bytes);

// Closes the process's standard input once the bytes written before it reach the process, so that the process reads the
// end of its input. A terminal has no end of input, so on a terminal the process simply receives no more input, and
// later writes are dropped.
void prProcessCloseInput(PrProcess* process);

// Copies up to `capacity` bytes of `stream` that arrived into `output`, and returns how many it copied. Returns zero
// once every byte that arrived has been read, and always if the process has a receive function. A process holds a
// bounded amount of unread output and stops reading its pipe while that much is held, so a program that writes more
// waits for its reader.
size_t prProcessRead(PrProcess* process, PrProcessStream stream, uint8_t* PR_NULLABLE output, size_t capacity);

// Returns what has become of the process so far. Safe on any thread while the process lives.
PrProcessState prProcessState(const PrProcess* process);

// Returns the system's id of the process. It stays the process's until the process is destroyed, even after it exits.
uint32_t prProcessId(const PrProcess* process);

// Ends the process at once, without letting it clean up. A process that already exited is left as it is. A backend's
// own header says how it ends one.
void prProcessKill(PrProcess* process);

// Resizes the terminal of a process that was started on one. `extent` is the columns and rows, each at least one.
// `pixelExtent` is their size in pixels, or zero if unknown. Programs read it to size images. The process is told that
// the size changed, by SIGWINCH on POSIX. A backend whose terminals have no pixel size ignores `pixelExtent`.
void prProcessTerminalResize(PrProcess* process, PrUVec2 extent, PrUVec2 pixelExtent);

// Writes to `*out` the parts that `flags` names of what the system reports of the leader of the foreground process
// group on the process's terminal. That leader is the process itself, unless it moved a job into the foreground, as a
// shell does. Returns NotSupported if the process was not started on a terminal or the backend cannot tell what runs on
// it, and NotFound if the leader has exited. On failure, `*out` is zeroed. The caller releases it with
// prProcessInfoReset either way.
PrStatus prProcessTerminalForegroundInfo(const PrProcess* process, PrProcessInfoFlags flags, PrProcessInfo* out);

// Writes to `*out` the parts that `flags` names of what the system reports of the process whose system id is `id`,
// which this launcher need not have started. Returns NotFound if no process has that id, and NotSupported if the
// launcher cannot tell. On failure, `*out` is zeroed. The caller releases it with prProcessInfoReset either way.
PrStatus prProcessLauncherInfo(PrProcessLauncher* launcher, uint32_t id, PrProcessInfoFlags flags, PrProcessInfo* out);

// Ends the process whose system id is `id` at once, as prProcessKill does, which this launcher need not have started.
// Returns NotFound if no process has that id, NotAllowed if the user may not end it, and NotSupported if the launcher
// cannot end it.
PrStatus prProcessLauncherEnd(PrProcessLauncher* launcher, uint32_t id);

// Frees the strings of `info` and zeroes it.
void prProcessInfoReset(PrProcessInfo* info);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
