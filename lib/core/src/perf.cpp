// Profiling: each thread's ring of the scopes that it recorded, and their reader.

#include "pr/perf.h"

#include "pr/alloc.h"
#include "pr/atomic.h"
#include "pr/count_of.h"

#include "core/src/config.h"

#if defined(PR_PERF) && !defined(PR_PLATFORM_PERF_NOW)
#error "a target without a default for the group binds PR_PLATFORM_PERF_NOW"
#endif

namespace pr_impl {

namespace {

#if defined(PR_PERF)

// The scopes that a thread's ring keeps: its latest.
constexpr uint64_t kRingScopes = 8192;

// A scope in a ring. Its fields are atomic, so that a reader reads a slot while its thread writes another, and detects
// a slot that its thread wrote again while the reader read it, by the ring's count of scopes written.
struct Slot {
    Atomic<const PrPerfSite*> site;
    Atomic<uint64_t> begin;
    Atomic<uint64_t> end;
    Atomic<uint64_t> sequence;
    Atomic<uint32_t> thread;
    Atomic<uint32_t> depth;
};

// A thread's ring. A thread claims a ring when it first records a scope, and gives it up when it ends, for the next
// thread that records one; rings are never freed, so a reader reaches every one of them. `written` counts the scopes
// ever written to it, whose last kRingScopes are in `slots`. Only the thread that holds the ring writes it.
struct Ring {
    Atomic<uint64_t> written;
    Atomic<bool> held;
    Ring* PR_NULLABLE next;     // set before the ring is published, and never after
    uint32_t thread;            // the number of the thread that holds the ring
    uint32_t depth;             // the scopes that the thread holds open
    Slot slots[kRingScopes];
};

Atomic<Ring*> gRings;
Atomic<uint32_t> gThreads;
Atomic<uint64_t> gSequence;

// The calling thread's ring, or null before it records a scope.
thread_local Ring* PR_NULLABLE tRing = nullptr;

Ring* claimRing() {
    Ring* ring = nullptr;
    for (Ring* each = gRings.load(); each != nullptr && ring == nullptr; each = each->next) {
        bool held = false;
        if (each->held.cas(held, true))
            ring = each;
    }
    if (ring == nullptr) {
        ring = allocZeroed<Ring>();
        ring->held.store(true);
        Ring* head = gRings.load();
        do {
            ring->next = head;
        } while (!gRings.cas(head, ring));
    }
    ring->thread = gThreads.fetchAdd(1) + 1;
    ring->depth = 0;
    tRing = ring;
    return ring;
}

Ring* threadRing() {
    return tRing != nullptr ? tRing : claimRing();
}

// Reads the scopes of `ring` whose sequences are from `cursor` up to `next`.
void readRing(const Ring* ring, uint64_t cursor, uint64_t next, PrPerfScopeFn fn, void* PR_NULLABLE context) {
    uint64_t written = ring->written.load();
    uint64_t first = written > kRingScopes ? written - kRingScopes : 0;
    PrPerfScope scopes[256];
    for (uint64_t at = first; at < written;) {
        uint32_t count = 0;
        uint64_t batch = at;
        for (; at < written && count < countOf(scopes); ++at) {
            const Slot& slot = ring->slots[at % kRingScopes];
            scopes[count++] = PrPerfScope{
                .site = slot.site.load(),
                .begin = slot.begin.load(),
                .end = slot.end.load(),
                .sequence = slot.sequence.load(),
                .thread = slot.thread.load(),
                .depth = slot.depth.load(),
            };
        }
        // The thread may have written past the ring's capacity while the batch was read, over its oldest slots.
        uint64_t now = ring->written.load();
        uint64_t intact = now > kRingScopes ? now - kRingScopes : 0;
        for (uint32_t i = 0; i < count; ++i) {
            if (batch + i >= intact && scopes[i].sequence >= cursor && scopes[i].sequence < next)
                fn(&scopes[i], context);
        }
    }
}

#endif

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prPerfEnabled(void) {
#if defined(PR_PERF)
    return true;
#else
    return false;
#endif
}

double prPerfMilliseconds(uint64_t ticks) {
#if defined(PR_PERF)
    return PR_PLATFORM_PERF_MILLISECONDS(ticks);
#else
    (void)ticks;
    return 0;
#endif
}

void prPerfRead(uint64_t* cursor, PrPerfScopeFn fn, void* PR_NULLABLE context) {
#if defined(PR_PERF)
    uint64_t next = gSequence.load() + 1;
    for (const Ring* ring = gRings.load(); ring != nullptr; ring = ring->next)
        readRing(ring, *cursor, next, fn, context);
    *cursor = next;
#else
    (void)fn;
    (void)context;
    *cursor = 0;
#endif
}

uint64_t prPerfCursor(void) {
#if defined(PR_PERF)
    return gSequence.load() + 1;
#else
    return 0;
#endif
}

void prPerfThreadEnded(void) {
#if defined(PR_PERF)
    if (tRing != nullptr) {
        tRing->held.store(false);
        tRing = nullptr;
    }
#endif
}

uint64_t prPerfScopeBegin(void) {
#if defined(PR_PERF)
    ++threadRing()->depth;
    return PR_PLATFORM_PERF_NOW();
#else
    return 0;
#endif
}

void prPerfScopeEnd(const PrPerfSite* site, uint64_t begin) {
#if defined(PR_PERF)
    uint64_t end = PR_PLATFORM_PERF_NOW();
    Ring* ring = threadRing();
    uint64_t written = ring->written.loadRelaxed();
    Slot& slot = ring->slots[written % kRingScopes];
    slot.site.storeRelaxed(site);
    slot.begin.storeRelaxed(begin);
    slot.end.storeRelaxed(end);
    slot.sequence.storeRelaxed(gSequence.fetchAdd(1) + 1);
    slot.thread.storeRelaxed(ring->thread);
    slot.depth.storeRelaxed(--ring->depth);
    ring->written.store(written + 1);
#else
    (void)site;
    (void)begin;
#endif
}
