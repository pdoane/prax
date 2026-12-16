#include "pr/perf.h"
#include "pr/string_ops.h"
#include "pr/string_view.h"
#include "pr/thread.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The scopes that a read collected whose names start with "test.", in the order of their sequences.
struct Collected {
    PrPerfScope scopes[64];
    uint32_t count;
};

void collect(const PrPerfScope* scope, void* PR_NULLABLE context) {
    Collected* collected = static_cast<Collected*>(context);
    if (!prStringStartsWith(PrStringView(scope->site->name), "test.") || collected->count == 64)
        return;
    uint32_t at = collected->count++;
    while (at > 0 && collected->scopes[at - 1].sequence > scope->sequence) {
        collected->scopes[at] = collected->scopes[at - 1];
        --at;
    }
    collected->scopes[at] = *scope;
}

void work() {
    PR_PERF_SCOPE("test.outer");
    {
        PR_PERF_SCOPE("test.inner");
        prThreadSleep(1);
    }
}

void workOnThread(void* PR_NULLABLE) {
    PR_PERF_SCOPE("test.thread");
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a scope is recorded with its depth, and a read takes each scope once") {
    uint64_t cursor = prPerfCursor();
    work();
    Collected first{};
    prPerfRead(&cursor, collect, &first);
    if (!prPerfEnabled()) {
        CHECK(first.count == 0);
        CHECK(prPerfMilliseconds(1000) == 0);
        return;
    }
    REQUIRE(first.count == 2);
    // The inner scope ends first, inside the outer one.
    CHECK(PrStringView(first.scopes[0].site->name) == "test.inner");
    CHECK(first.scopes[0].depth == 1);
    CHECK(PrStringView(first.scopes[1].site->name) == "test.outer");
    CHECK(first.scopes[1].depth == 0);
    CHECK(first.scopes[0].thread == first.scopes[1].thread);
    CHECK(first.scopes[1].begin <= first.scopes[0].begin);
    CHECK(first.scopes[0].end <= first.scopes[1].end);
    CHECK(prPerfMilliseconds(first.scopes[0].end - first.scopes[0].begin) >= 0.5);
    Collected again{};
    prPerfRead(&cursor, collect, &again);
    CHECK(again.count == 0);
}

TEST_CASE("each thread records into its own ring, under its own number" * doctest::skip(!prThreadSupported())) {
    if (!prPerfEnabled())
        return;
    PR_PERF_SCOPE("test.main");
    uint64_t cursor = prPerfCursor();
    PrThread thread;
    prThreadStart(&thread, workOnThread, nullptr);
    prThreadJoin(&thread);
    work();
    Collected collected{};
    prPerfRead(&cursor, collect, &collected);
    REQUIRE(collected.count == 3);
    CHECK(PrStringView(collected.scopes[0].site->name) == "test.thread");
    CHECK(collected.scopes[0].depth == 0);
    CHECK(collected.scopes[0].thread != collected.scopes[1].thread);
}

TEST_CASE("a ring keeps its latest scopes once it is full") {
    if (!prPerfEnabled())
        return;
    uint64_t cursor = prPerfCursor();
    for (uint32_t i = 0; i < 20000; ++i) {
        PR_PERF_SCOPE("test.many");
    }
    struct Count {
        uint32_t scopes;
        uint64_t last;
    } count{};
    prPerfRead(&cursor, [](const PrPerfScope* scope, void* PR_NULLABLE context) {
        Count* counted = static_cast<Count*>(context);
        ++counted->scopes;
        counted->last = scope->sequence;
    }, &count);
    CHECK(count.scopes == 8192);
    CHECK(count.last + 1 == cursor);
}
