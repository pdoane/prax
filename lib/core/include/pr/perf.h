// Profiling: the scopes of work that a profiler reads, timed on the platform's performance counter.
//
// A scope records where it ran, on which thread, at what depth within the thread's other scopes, and when it began and
// ended. A reader (prPerfRead) collects what every thread recorded since it last looked. Profiling is for the people
// and the tools that measure the code, and nothing that the code does may depend on it: a scope records and returns
// nothing to the code that it measures. The scopes exist in a build with PR_PERF, which the configurations for
// development and profiling set, and compile to nothing elsewhere, as in what ships, where a reader finds none.
//
// PR_PERF_SCOPE("name") times the rest of its block in C++. In C, PR_PERF_BEGIN(token, "name") and PR_PERF_END(token)
// time what is between them, on one thread. A name is a string literal, conventionally the module and the work, as
// "html.paint".

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Where a scope is in the code: one for each use of the macros, which lives as long as the program.
typedef struct PrPerfSite {
    const char* name;
} PrPerfSite;

// A scope that a thread recorded. Its times are ticks of the performance counter, which only a difference of
// (prPerfMilliseconds) and a comparison with another scope's give meaning to. `sequence` orders the scopes by when they
// ended, across every thread, from 1. `thread` numbers the thread from 1, in the order that threads first recorded a
// scope, and `depth` counts the scopes of the thread that held it, from 0.
typedef struct PrPerfScope {
    const PrPerfSite* site;
    uint64_t begin;
    uint64_t end;
    uint64_t sequence;
    uint32_t thread;
    uint32_t depth;
} PrPerfScope;

// Returns true if the build records scopes (PR_PERF).
bool prPerfEnabled(void);

// Returns a difference of the performance counter's ticks in milliseconds.
double prPerfMilliseconds(uint64_t ticks);

// Called with each scope that prPerfRead collects.
typedef void (*PrPerfScopeFn)(const PrPerfScope* scope, void* PR_NULLABLE context);

// Calls `fn` with each scope that ended from `*cursor` on, each thread's in the order that they ended, and sets
// `*cursor` past the last. A reader that starts its cursor at 0 reads what is left of everything; one that starts it at
// prPerfCursor() reads what ends from then on. Each thread keeps its latest scopes in a ring, so a reader that waits
// too long misses the oldest. Any thread may read while the others record, and a scope that another thread ends while
// the read runs may be left out. The calling thread's own scopes that ended before the call are all read.
void prPerfRead(uint64_t* cursor, PrPerfScopeFn fn, void* PR_NULLABLE context);

// Returns the cursor of the scopes that end from now on.
uint64_t prPerfCursor(void);

// Gives up the calling thread's ring of scopes, if it has one, for a thread that starts later to take. A backend of
// threads calls it as each thread that it starts ends, after the thread's function returns (PrThreadRunFn).
void prPerfThreadEnded(void);

// The recording that the macros expand to. Use the macros.
uint64_t prPerfScopeBegin(void);
void prPerfScopeEnd(const PrPerfSite* site, uint64_t begin);

#if defined(__cplusplus)
}
#endif

// Joins two tokens once they are expanded, for the names that the macros declare.
#define PR_PERF_JOIN_(a, b) a##b
#define PR_PERF_JOIN(a, b) PR_PERF_JOIN_(a, b)

#if defined(PR_PERF)

// Records a scope from PR_PERF_BEGIN to the PR_PERF_END of the same token, which ends it on the same thread.
#define PR_PERF_BEGIN(token, name)                                                                                      \
    static const PrPerfSite PR_PERF_JOIN(token, Site) = {name};                                                         \
    uint64_t token = prPerfScopeBegin()
#define PR_PERF_END(token) prPerfScopeEnd(&PR_PERF_JOIN(token, Site), token)

#if defined(__cplusplus)

namespace pr {

// Records a scope from its construction to its destruction (PR_PERF_SCOPE).
class PerfScope {
public:
    explicit PerfScope(const PrPerfSite* site) : site_(site), begin_(prPerfScopeBegin()) {}
    ~PerfScope() { prPerfScopeEnd(site_, begin_); }
    PerfScope(const PerfScope&) = delete;
    PerfScope& operator=(const PerfScope&) = delete;

private:
    const PrPerfSite* site_;
    uint64_t begin_;
};

} // namespace pr

// Records a scope from here to the end of the block.
#define PR_PERF_SCOPE(name)                                                                                             \
    static const PrPerfSite PR_PERF_JOIN(prPerfSite, __LINE__) = {name};                                                \
    ::pr::PerfScope PR_PERF_JOIN(prPerfScope, __LINE__)(&PR_PERF_JOIN(prPerfSite, __LINE__))

#endif

#else

// Without PR_PERF, the macros record nothing.
#define PR_PERF_BEGIN(token, name) ((void)0)
#define PR_PERF_END(token) ((void)0)
#define PR_PERF_SCOPE(name) ((void)0)

#endif

PR_ASSUME_NONNULL_END
