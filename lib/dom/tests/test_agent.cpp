#include "pr/atomic.h"
#include "pr/dom.h"
#include "pr/string.h"
#include "pr/thread.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

struct Posts {
    PrDomAgent* agent;
    String ran;
    Atomic<uint32_t> wakes{};
    bool running = false;           // the script of the agent's engine runs
    uint32_t requeue = 0;           // microtasks that a checkpoint's step still queues
};

void appendA(void* PR_NULLABLE context) {
    static_cast<Posts*>(context)->ran.append('a');
}

void appendB(void* PR_NULLABLE context) {
    static_cast<Posts*>(context)->ran.append('b');
}

void woken(void* PR_NULLABLE context) {
    static_cast<Posts*>(context)->wakes.fetchAdd(1);
}

void postFromThread(void* PR_NULLABLE context) {
    Posts* posts = static_cast<Posts*>(context);
    prDomAgentPost(posts->agent, appendA, posts);
    prDomAgentPost(posts->agent, appendB, posts);
}

bool running(void* PR_NULLABLE context) {
    return static_cast<Posts*>(context)->running;
}

void microtaskM(void* PR_NULLABLE data) {
    static_cast<Posts*>(data)->ran.append('m');
}

void dropped(void* PR_NULLABLE data) {
    static_cast<Posts*>(data)->ran.append('d');
}

// A microtask that queues another and performs a checkpoint, which does nothing while one runs.
void microtaskNested(void* PR_NULLABLE data) {
    Posts* posts = static_cast<Posts*>(data);
    posts->ran.append('n');
    prDomAgentQueueMicrotask(posts->agent, microtaskM, dropped, posts);
    prDomAgentPerformMicrotaskCheckpoint(posts->agent);
    posts->ran.append('N');
}

void checkpointed(void* PR_NULLABLE context, PrDomAgent* agent) {
    Posts* posts = static_cast<Posts*>(context);
    CHECK(agent == posts->agent);
    posts->ran.append('c');
    if (posts->requeue != 0) {
        --posts->requeue;
        prDomAgentQueueMicrotask(agent, microtaskM, dropped, posts);
    }
}

PrDomAgentScript scriptOf(Posts* posts) {
    return {.running = running, .checkpointed = checkpointed, .context = posts};
}

void update(void* PR_NULLABLE context) {
    static_cast<Posts*>(context)->ran.append('u');
}

void stopFromThread(void* PR_NULLABLE context) {
    prDomAgentStop(static_cast<Posts*>(context)->agent);
}

// Microtasks that each are their index into `ids`, check that they run in their turn, and queue two more while any of
// the 6000 are left, so that the queue's head passes its compaction while microtasks wait behind it.
struct Order {
    PrDomAgent* agent;
    uint32_t ids[6000];
    uint32_t queued;
    uint32_t ran;
    bool ordered;
};
Order order;

void runInOrder(void* PR_NULLABLE data) {
    order.ordered = order.ordered && *static_cast<uint32_t*>(data) == order.ran;
    ++order.ran;
    for (uint32_t i = 0; i < 2 && order.queued < 6000; ++i, ++order.queued)
        prDomAgentQueueMicrotask(order.agent, runInOrder, nullptr, &order.ids[order.queued]);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a task posted from another thread wakes the host and runs on the agent's thread in the order posted" *
        doctest::skip(!prThreadSupported())) {
    PrDomAgent* agent = prDomAgentCreate(manualClock(), nullptr);
    Posts posts{agent, ""};
    prDomAgentSetWake(agent, woken, &posts);
    CHECK(prDomAgentIsIdle(agent));
    PrThread thread{};
    prThreadStart(&thread, postFromThread, &posts);
    prThreadJoin(&thread);
    CHECK(posts.wakes.load() == 2);
    CHECK(posts.ran.isEmpty());
    CHECK(!prDomAgentIsIdle(agent));
    CHECK(prDomAgentNextTaskDelay(agent) == 0);
    CHECK(prDomAgentRunTask(agent));
    CHECK(posts.ran == "a");
    CHECK(prDomAgentRunTask(agent));
    CHECK(posts.ran == "ab");
    CHECK(!prDomAgentRunTask(agent));
    CHECK(prDomAgentIsIdle(agent));
    CHECK(prDomAgentNextTaskDelay(agent) == -1);
    prDomAgentDestroy(agent);
}

TEST_CASE("an agent runs the tasks posted to it that have not run when it is destroyed") {
    PrDomAgent* agent = prDomAgentCreate(manualClock(), nullptr);
    Posts posts{agent, ""};
    prDomAgentPost(agent, appendA, &posts);
    prDomAgentDestroy(agent);
    CHECK(posts.ran == "a");
}

TEST_CASE("an agent's loop waits for a posted task, runs it with its checkpoints, then updates, until it stops" *
        doctest::skip(!prThreadSupported())) {
    Posts posts{};
    posts.agent = prDomAgentCreate(manualClock(), nullptr);
    PrDomAgentScript script = scriptOf(&posts);
    prDomAgentAddScript(posts.agent, &script);
    prDomAgentAddUpdate(posts.agent, update, &posts);
    // A wait with nothing to run lasts its time.
    CHECK(prDomAgentWait(posts.agent, 5));
    PrThread thread{};
    prThreadStart(&thread, postFromThread, &posts);
    prThreadJoin(&thread);
    CHECK(prDomAgentWait(posts.agent, -1));
    prDomAgentRun(posts.agent, 1000);
    CHECK(posts.ran == "acbcu");
    // A removed hook is no longer called, and a run with no task still updates.
    prDomAgentRemoveScript(posts.agent, &posts);
    posts.ran.clear();
    prDomAgentRun(posts.agent, 1000);
    CHECK(posts.ran == "u");
    prThreadStart(&thread, stopFromThread, &posts);
    prThreadJoin(&thread);
    CHECK_FALSE(prDomAgentWait(posts.agent, -1));
    CHECK_FALSE(prDomAgentWait(posts.agent, 0));
    prDomAgentRemoveUpdate(posts.agent, update, &posts);
    prDomAgentDestroy(posts.agent);
}

TEST_CASE("an agent's checkpoint runs its microtasks in order, then its engines' steps, while they queue more") {
    Posts posts{prDomAgentCreate(manualClock(), nullptr), ""};
    PrDomAgentScript script = scriptOf(&posts);
    prDomAgentAddScript(posts.agent, &script);
    prDomAgentQueueMicrotask(posts.agent, microtaskNested, dropped, &posts);
    prDomAgentQueueMicrotask(posts.agent, microtaskM, dropped, &posts);
    CHECK(posts.ran.isEmpty());
    // The nested checkpoint does nothing, and the microtask that it queued runs after those queued before it.
    posts.requeue = 2;
    prDomAgentPerformMicrotaskCheckpoint(posts.agent);
    CHECK(posts.ran == "nNmmcmcmc");
    // An empty queue still ends in the steps.
    posts.ran.clear();
    prDomAgentPerformMicrotaskCheckpoint(posts.agent);
    CHECK(posts.ran == "c");
    prDomAgentRemoveScript(posts.agent, &posts);
    prDomAgentDestroy(posts.agent);
}

TEST_CASE("an agent's script runs while one of its engines says so, and its destruction drops its microtasks") {
    Posts posts{prDomAgentCreate(manualClock(), nullptr), ""};
    CHECK_FALSE(prDomAgentScriptRunning(posts.agent));
    PrDomAgentScript script = scriptOf(&posts);
    prDomAgentAddScript(posts.agent, &script);
    CHECK_FALSE(prDomAgentScriptRunning(posts.agent));
    posts.running = true;
    CHECK(prDomAgentScriptRunning(posts.agent));
    prDomAgentRemoveScript(posts.agent, &posts);
    CHECK_FALSE(prDomAgentScriptRunning(posts.agent));
    prDomAgentQueueMicrotask(posts.agent, microtaskM, dropped, &posts);
    prDomAgentQueueMicrotask(posts.agent, microtaskM, nullptr, &posts);
    prDomAgentQueueMicrotask(posts.agent, microtaskM, dropped, &posts);
    prDomAgentDestroy(posts.agent);
    CHECK(posts.ran == "dd");
}

TEST_CASE("an agent's microtasks that keep queueing others run in order through the queue's compaction") {
    order.agent = prDomAgentCreate(manualClock(), nullptr);
    order.queued = 1500;
    order.ran = 0;
    order.ordered = true;
    for (uint32_t i = 0; i < 6000; ++i)
        order.ids[i] = i;
    for (uint32_t i = 0; i < order.queued; ++i)
        prDomAgentQueueMicrotask(order.agent, runInOrder, nullptr, &order.ids[i]);
    prDomAgentPerformMicrotaskCheckpoint(order.agent);
    CHECK(order.ran == 6000);
    CHECK(order.ordered);
    prDomAgentDestroy(order.agent);
}
