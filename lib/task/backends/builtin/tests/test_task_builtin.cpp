#include "pr/alloc.h"
#include "pr/atomic.h"
#include "pr/task_builtin.h"
#include "pr/thread.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

// The calls of a loop: the number of calls for each index, and the threads that made them.
struct Calls {
    Atomic<uint32_t> counts[1000];
    Atomic<uint32_t> threads[8];    // by thread number, the number of calls that the thread made
};

void count(void* PR_NULLABLE context, uint32_t index, uint32_t thread) {
    Calls* calls = static_cast<Calls*>(context);
    calls->counts[index].fetchAdd(1);
    calls->threads[thread].fetchAdd(1);
}

// Returns the number of threads that made calls, and checks that none is numbered `width` or above.
uint32_t threadsUsed(const Calls& calls, uint32_t width) {
    uint32_t threads = 0;
    for (uint32_t t = 0; t < 8; ++t) {
        if (calls.threads[t].load() == 0)
            continue;
        CHECK(t < width);
        ++threads;
    }
    return threads;
}

// Waits until `value` reaches `target`, or about ten seconds pass. Returns true if it did.
bool waitFor(const Atomic<uint32_t>& value, uint32_t target) {
    for (uint32_t i = 0; i < 100000 && value.load() < target; ++i)
        prThreadSleep(0.1);
    return value.load() >= target;
}

void signal(void* PR_NULLABLE context) {
    static_cast<Atomic<uint32_t>*>(context)->fetchAdd(1);
}

// Checks that the loop called every index below `count` once, and that each thread number made its calls one at a time:
// a call sets its number's flag, which no other call may find set.
struct Checked {
    PrTaskPool* pool;
    Atomic<uint32_t> counts[1000];
    Atomic<uint32_t> busy[8];
    Atomic<uint32_t> overlaps;

    void call(uint32_t index, uint32_t thread) {
        if (busy[thread].exchange(1) != 0)
            overlaps.fetchAdd(1);
        counts[index].fetchAdd(1);
        busy[thread].store(0);
    }

    bool once(uint32_t count) const {
        bool all = true;
        for (uint32_t i = 0; i < count; ++i)
            all = all && counts[i].load() == 1;
        return all && overlaps.load() == 0;
    }
};

void checked(void* PR_NULLABLE context, uint32_t index, uint32_t thread) {
    static_cast<Checked*>(context)->call(index, thread);
}

// A tree of loops `depth` deep: each index of a loop at a depth above 1 starts a loop of its own, `fanout` wide, as a
// join or a continued loop, and each loop at depth 1 counts its indices. A continued loop's continuation finishes its
// parent's index, whose continuation, once all of its indices finish, finishes its own parent's, up to the root.
struct Tree {
    PrTaskPool* pool;
    uint32_t fanout;
    bool continued;
    Atomic<uint32_t> leaves;
    Atomic<uint32_t> finished;      // set once the root's loop finishes
};

struct Node {
    Tree* tree;
    Node* PR_NULLABLE parent;       // the node whose index started this node's loop, or null for the root
    uint32_t depth;
    Atomic<uint32_t> left;          // the indices of a continued loop whose subtrees have not finished
};

void startNode(Tree* tree, Node* PR_NULLABLE parent, uint32_t depth);

// Finishes one index of `node`, and the node itself once its last index finishes.
void finishIndex(Node* node) {
    if (node->left.fetchSub(1) != 1)
        return;
    Node* parent = node->parent;
    Tree* tree = node->tree;
    prMemoryFree(node);
    if (parent != nullptr)
        finishIndex(parent);
    else
        tree->finished.store(1);
}

void nodeIndex(void* PR_NULLABLE context, uint32_t, uint32_t) {
    Node* node = static_cast<Node*>(context);
    Tree* tree = node->tree;
    if (node->depth == 1) {
        tree->leaves.fetchAdd(1);
        if (tree->continued)
            finishIndex(node);
        return;
    }
    startNode(tree, tree->continued ? node : nullptr, node->depth - 1);
}

void startNode(Tree* tree, Node* PR_NULLABLE parent, uint32_t depth) {
    if (!tree->continued) {
        Node node{tree, nullptr, depth, {}};
        prTaskPoolRun(tree->pool, tree->fanout, prTaskPoolWidth(tree->pool), nodeIndex, &node);
        return;
    }
    Node* node = allocZeroed<Node>();
    node->tree = tree;
    node->parent = parent;
    node->depth = depth;
    // One more than the indices, which the continuation releases, so that the node outlives its loop.
    node->left.store(tree->fanout + 1);
    prTaskPoolStart(tree->pool, tree->fanout, prTaskPoolWidth(tree->pool), nodeIndex, node,
        [](void* PR_NULLABLE context) { finishIndex(static_cast<Node*>(context)); }, node);
}

// Runs a tree of loops on a pool of `threads` threads, as joins or continued loops, and checks that every leaf ran.
void runTree(uint32_t threads, uint32_t depth, uint32_t fanout, bool continued) {
    PrTaskPool* pool = prTaskBuiltinCreate(threads);
    Tree tree{pool, fanout, continued, {}, {}};
    startNode(&tree, nullptr, depth);
    if (!continued)
        tree.finished.store(1);
    uint32_t leaves = 1;
    for (uint32_t i = 0; i < depth; ++i)
        leaves *= fanout;
    CHECK(waitFor(tree.finished, 1));
    CHECK(tree.leaves.load() == leaves);
    prTaskPoolDestroy(pool);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a loop calls each index once, from the pool's threads and the caller's" *
        doctest::skip(!prThreadSupported())) {
    PrTaskPool* pool = prTaskBuiltinCreate(3);
    CHECK(prTaskPoolWidth(pool) == 4);
    for (uint32_t loop = 0; loop < 20; ++loop) {
        Calls calls{};
        prTaskPoolRun(pool, 1000, prTaskPoolWidth(pool), count, &calls);
        bool once = true;
        for (const Atomic<uint32_t>& c : calls.counts)
            once = once && c.load() == 1;
        CHECK(once);
        uint32_t total = 0;
        for (uint32_t t = 0; t < 4; ++t)
            total += calls.threads[t].load();
        CHECK(total == 1000);
    }
    prTaskPoolDestroy(pool);
}

TEST_CASE("a pool of no threads runs a loop on the caller's") {
    PrTaskPool* pool = prTaskBuiltinCreate(0);
    Calls calls{};
    prTaskPoolRun(pool, 10, 4, count, &calls);
    CHECK(calls.threads[0].load() == 10);
    CHECK(calls.counts[9].load() == 1);
    prTaskPoolDestroy(pool);
    CHECK(prThreadHardwareCount() >= 1);
}

TEST_CASE("a loop runs on no more threads than its width, each numbered below it") {
    PrTaskPool* pool = prTaskBuiltinCreate(7);
    for (uint32_t width = 1; width <= 3; ++width) {
        for (uint32_t loop = 0; loop < 20; ++loop) {
            Calls calls{};
            prTaskPoolRun(pool, 1000, width, count, &calls);
            CHECK(threadsUsed(calls, width) <= width);
            uint32_t total = 0;
            for (const Atomic<uint32_t>& t : calls.threads)
                total += t.load();
            CHECK(total == 1000);
        }
    }
    prTaskPoolDestroy(pool);
}

TEST_CASE("a loop of fewer indices than threads runs on no more threads than it has indices") {
    PrTaskPool* pool = prTaskBuiltinCreate(7);
    for (uint32_t loop = 0; loop < 50; ++loop) {
        Calls calls{};
        prTaskPoolRun(pool, 2, prTaskPoolWidth(pool), count, &calls);
        CHECK(threadsUsed(calls, 2) <= 2);
        CHECK(calls.counts[0].load() == 1);
        CHECK(calls.counts[1].load() == 1);
    }
    prTaskPoolDestroy(pool);
}

TEST_CASE("every job posted runs once, from any thread, before the pool is destroyed" *
        doctest::skip(!prThreadSupported())) {
    PrTaskPool* pool = prTaskBuiltinCreate(3);
    Atomic<uint32_t> runs{};
    auto job = [](void* PR_NULLABLE context) { static_cast<Atomic<uint32_t>*>(context)->fetchAdd(1); };
    PrThread poster;
    struct Posting {
        PrTaskPool* pool;
        Atomic<uint32_t>* runs;
        PrTaskJobFn job;
    } posting{pool, &runs, job};
    prThreadStart(&poster, [](void* PR_NULLABLE context) {
        Posting* p = static_cast<Posting*>(context);
        for (uint32_t i = 0; i < 100; ++i)
            prTaskPoolPost(p->pool, p->job, p->runs);
    }, &posting);
    for (uint32_t i = 0; i < 100; ++i)
        prTaskPoolPost(pool, job, &runs);
    prThreadJoin(&poster);
    prTaskPoolDestroy(pool);
    CHECK(runs.load() == 200);
}

TEST_CASE("a loop runs while a job blocks one of the pool's threads" * doctest::skip(!prThreadSupported())) {
    PrTaskPool* pool = prTaskBuiltinCreate(2);
    Atomic<uint32_t> release{};
    prTaskPoolPost(pool, [](void* PR_NULLABLE context) {
        Atomic<uint32_t>* until = static_cast<Atomic<uint32_t>*>(context);
        while (until->load() == 0)
            prThreadSleep(0.1);
    }, &release);
    Calls calls{};
    prTaskPoolRun(pool, 1000, 3, count, &calls);
    for (uint32_t i = 0; i < 1000; ++i)
        CHECK(calls.counts[i].load() == 1);
    release.store(1);
    prTaskPoolDestroy(pool);
}

TEST_CASE("a pool of no threads runs a job on the thread that posts it") {
    PrTaskPool* pool = prTaskBuiltinCreate(0);
    uint32_t runs = 0;
    prTaskPoolPost(pool, [](void* PR_NULLABLE context) { ++*static_cast<uint32_t*>(context); }, &runs);
    CHECK(runs == 1);
    prTaskPoolDestroy(pool);
}

TEST_CASE("in a build without threads, a pool has none, and runs its loops and jobs on the caller" *
        doctest::skip(prThreadSupported())) {
    PrTaskPool* pool = prTaskBuiltinCreate(3);
    CHECK(prTaskPoolWidth(pool) == 1);
    Calls calls{};
    prTaskPoolRun(pool, 10, 4, count, &calls);
    CHECK(calls.threads[0].load() == 10);
    Atomic<uint32_t> done{};
    prTaskPoolStart(pool, 10, 4, count, &calls, signal, &done);
    CHECK(done.load() == 1);
    CHECK(calls.threads[0].load() == 20);
    uint32_t runs = 0;
    prTaskPoolPost(pool, [](void* PR_NULLABLE context) { ++*static_cast<uint32_t*>(context); }, &runs);
    CHECK(runs == 1);
    prTaskPoolDestroy(pool);
}

TEST_CASE("loops joined from several threads at once on one pool each call every index once" *
        doctest::skip(!prThreadSupported())) {
    PrTaskPool* pool = prTaskBuiltinCreate(3);
    struct Joiner {
        PrTaskPool* pool;
        bool ok = true;
    };
    auto join = [](void* PR_NULLABLE context) {
        Joiner* joiner = static_cast<Joiner*>(context);
        for (uint32_t loop = 0; loop < 50; ++loop) {
            Checked* calls = allocZeroed<Checked>();
            prTaskPoolRun(joiner->pool, 1000, prTaskPoolWidth(joiner->pool), checked, calls);
            joiner->ok = joiner->ok && calls->once(1000);
            prMemoryFree(calls);
        }
    };
    Joiner joiners[3] = {{pool}, {pool}, {pool}};
    PrThread threads[2];
    prThreadStart(&threads[0], join, &joiners[0]);
    prThreadStart(&threads[1], join, &joiners[1]);
    join(&joiners[2]);
    prThreadJoin(&threads[0]);
    prThreadJoin(&threads[1]);
    for (const Joiner& joiner : joiners)
        CHECK(joiner.ok);
    prTaskPoolDestroy(pool);
}

TEST_CASE("a continued loop calls every index once on the pool's threads, and then its continuation" *
        doctest::skip(!prThreadSupported())) {
    PrTaskPool* pool = prTaskBuiltinCreate(3);
    constexpr uint32_t kWidths[] = {1, 2, 3, 8};
    for (uint32_t width : kWidths) {
        Checked* calls = allocZeroed<Checked>();
        Atomic<uint32_t> done{};
        prTaskPoolStart(pool, 1000, width, checked, calls, signal, &done);
        CHECK(waitFor(done, 1));
        CHECK(calls->once(1000));
        CHECK(done.load() == 1);
        prMemoryFree(calls);
    }
    Atomic<uint32_t> done{};
    prTaskPoolStart(pool, 0, 4, checked, nullptr, signal, &done);
    CHECK(waitFor(done, 1));
    prTaskPoolDestroy(pool);
}

TEST_CASE("a job continues a loop of its own, which runs while the job's thread is free" *
        doctest::skip(!prThreadSupported())) {
    // One thread: the loop can run only once the job that started it has returned.
    PrTaskPool* pool = prTaskBuiltinCreate(1);
    struct Work {
        PrTaskPool* pool;
        Checked calls;
        Atomic<uint32_t> done;
    };
    Work* work = allocZeroed<Work>();
    work->pool = pool;
    prTaskPoolPost(pool, [](void* PR_NULLABLE context) {
        Work* w = static_cast<Work*>(context);
        prTaskPoolStart(w->pool, 100, 4, checked, &w->calls, signal, &w->done);
    }, work);
    CHECK(waitFor(work->done, 1));
    CHECK(work->calls.once(100));
    prMemoryFree(work);
    prTaskPoolDestroy(pool);
}

TEST_CASE("a job joins a loop of its own on its pool, though every other thread is busy" *
        doctest::skip(!prThreadSupported())) {
    PrTaskPool* pool = prTaskBuiltinCreate(2);
    Atomic<uint32_t> release{};
    prTaskPoolPost(pool, [](void* PR_NULLABLE context) {
        Atomic<uint32_t>* until = static_cast<Atomic<uint32_t>*>(context);
        while (until->load() == 0)
            prThreadSleep(0.1);
    }, &release);
    struct Work {
        PrTaskPool* pool;
        Checked calls;
        Atomic<uint32_t> done;
    };
    Work* work = allocZeroed<Work>();
    work->pool = pool;
    prTaskPoolPost(pool, [](void* PR_NULLABLE context) {
        Work* w = static_cast<Work*>(context);
        prTaskPoolRun(w->pool, 1000, 3, checked, &w->calls);
        w->done.store(1);
    }, work);
    CHECK(waitFor(work->done, 1));
    CHECK(work->calls.once(1000));
    release.store(1);
    prMemoryFree(work);
    prTaskPoolDestroy(pool);
}

TEST_CASE("loops nested in the calls of loops finish, joined or continued, on one thread and on several") {
    constexpr uint32_t kThreads[] = {0, 1, 3, 7};
    for (uint32_t threads : kThreads) {
        CAPTURE(threads);
        runTree(threads, 5, 4, false);
        runTree(threads, 5, 4, true);
        // Deep and narrow: each loop's one index starts the next loop.
        runTree(threads, 64, 1, false);
        runTree(threads, 64, 1, true);
        runTree(threads, 12, 2, true);
    }
}

TEST_CASE("a pool of no threads runs a continued loop and its continuation on the caller, before it returns") {
    PrTaskPool* pool = prTaskBuiltinCreate(0);
    Calls calls{};
    Atomic<uint32_t> done{};
    prTaskPoolStart(pool, 10, 4, count, &calls, signal, &done);
    CHECK(done.load() == 1);
    CHECK(calls.threads[0].load() == 10);
    prTaskPoolDestroy(pool);
}
