#include "pr/net_backend.h"
#include "pr/net_null.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "tools/harness/harness_clock.h"

#include "tools/harness/test.h"

using namespace harness;

namespace pr_impl {

namespace {

struct Ran {
    PrNet* net;
    String order;
};

void second(void* PR_NULLABLE context) {
    static_cast<Ran*>(context)->order.append('2');
}

void first(void* PR_NULLABLE context) {
    Ran* ran = static_cast<Ran*>(context);
    ran->order.append('1');
    prNetPost(ran->net, second, ran);
}

void connected(void*, PrNetStream*, PrNetStreamEvent) {}

// One end of a pair, and what it observed: its events as letters, and the bytes it read.
struct Side {
    String events;
    String read;
};

void recordPair(void* PR_NULLABLE context, PrNetStream* stream, PrNetStreamEvent event) {
    Side* side = static_cast<Side*>(context);
    constexpr char kLetters[] = "ORWEF";
    side->events.append(kLetters[event]);
    if (event != PrNetStreamEvent_Readable && event != PrNetStreamEvent_End)
        return;
    uint8_t buffer[4];
    for (size_t size; (size = prNetStreamRead(stream, buffer, sizeof(buffer))) != 0;)
        side->read.append(PrStringView(reinterpret_cast<const char*>(buffer), size));
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the null network runs its tasks only when run, in order, with the tasks that they post") {
    PrNet* net = prNetNullCreate(manualClock());
    Ran ran{net, ""};
    prNetPost(net, first, &ran);
    CHECK(ran.order.isEmpty());
    CHECK(prNetNullRun(net));
    CHECK(ran.order == "12");
    CHECK(!prNetNullRun(net));
    prNetDestroy(net);
}

TEST_CASE("the null network runs what is still posted when it is destroyed") {
    PrNet* net = prNetNullCreate(manualClock());
    Ran ran{net, ""};
    prNetPost(net, first, &ran);
    prNetDestroy(net);
    CHECK(ran.order == "12");
}

TEST_CASE("a pass of the timers runs a timer that sets itself again with no delay once, and ends") {
    struct Again {
        PrNetTimer* timer = nullptr;
        uint32_t runs = 0;
    } again;
    PrNet* net = prNetNullCreate(manualClock());
    again.timer = prNetTimerCreate(net, [](void* PR_NULLABLE context) {
        Again& a = *static_cast<Again*>(context);
        ++a.runs;
        prNetTimerSet(a.timer, 0);
    }, &again);
    prNetTimerSet(again.timer, 0);
    prNetBackendRunTimers(net);
    CHECK(again.runs == 1);
    prNetBackendRunTimers(net);
    CHECK(again.runs == 2);
    prNetTimerDestroy(again.timer);
    prNetDestroy(net);
}

TEST_CASE("the null network's timers fire as its owner moves its clock, each in turn, and not once cancelled") {
    struct Fired {
        PrNet* net;
        PrNetTimer* later = nullptr;
        String order;
    };
    PrNet* net = prNetNullCreate(manualClock());
    Fired fired{.net = net};
    PrNetTimer* first = prNetTimerCreate(net, [](void* PR_NULLABLE context) {
        Fired& f = *static_cast<Fired*>(context);
        f.order.append('1');
        // A timer that a timer sets fires at its own time, within the same advance.
        prNetTimerSet(f.later, 2000);
    }, &fired);
    fired.later = prNetTimerCreate(net, [](void* PR_NULLABLE context) {
        static_cast<Fired*>(context)->order.append('2');
    }, &fired);
    PrNetTimer* cancelled = prNetTimerCreate(net, [](void* PR_NULLABLE context) {
        static_cast<Fired*>(context)->order.append('x');
    }, &fired);
    prNetTimerSet(first, 5000);
    prNetTimerSet(cancelled, 6000);
    prNetTimerCancel(cancelled);
    CHECK(prNetTimerIsSet(first));
    CHECK(!prNetTimerIsSet(cancelled));
    prNetNullRun(net);
    CHECK(fired.order.isEmpty());
    prNetNullAdvance(net, 4000);
    CHECK(fired.order.isEmpty());
    prNetNullAdvance(net, 2000);
    CHECK(fired.order == "1");
    CHECK(prNetTimerIsSet(fired.later));
    prNetNullAdvance(net, 10000);
    CHECK(fired.order == "12");
    CHECK(!prNetTimerIsSet(first));
    prNetTimerDestroy(first);
    prNetTimerDestroy(fired.later);
    prNetTimerDestroy(cancelled);
    prNetDestroy(net);
}

TEST_CASE("the null network connects to nothing") {
    PrNet* net = prNetNullCreate(manualClock());
    PrNetStream* stream = nullptr;
    PrNetConnectDesc desc{.host = "localhost", .port = 80, .event = connected};
    CHECK(prNetConnect(net, &desc, &stream) == PrStatus_NotSupported);
    CHECK(stream == nullptr);
    prNetDestroy(net);
}

TEST_CASE("the two ends of a pair open, read what the other writes in order, and end when the other does") {
    PrNet* net = prNetNullCreate(manualClock());
    Side first;
    Side second;
    PrNetStream* a = nullptr;
    PrNetStream* b = nullptr;
    prNetNullCreatePair(net, recordPair, &first, &second, &a, &b);
    prNetStreamWrite(a, prStringBytes("hello "));
    prNetStreamWrite(a, prStringBytes("world"));
    CHECK(second.read.isEmpty());
    prNetNullRun(net);
    CHECK(first.events == "OW");
    CHECK(second.events == "OR");
    CHECK(second.read == "hello world");
    prNetStreamWrite(b, prStringBytes("reply"));
    CHECK(prNetStreamFinish(b) == PrStatus_Ok);
    prNetStreamWrite(b, prStringBytes("dropped"));
    prNetNullRun(net);
    CHECK(first.read == "reply");
    CHECK(first.events == "OWRE");
    prNetStreamDestroy(a);
    prNetStreamWrite(b, prStringBytes("to no one"));
    prNetNullRun(net);
    prNetStreamDestroy(b);
    prNetDestroy(net);
}

TEST_CASE("an end may destroy itself during its own callback, after the other end is gone") {
    PrNet* net = prNetNullCreate(manualClock());
    PrNetStream* a = nullptr;
    PrNetStream* b = nullptr;
    auto destroyOnEnd = [](void*, PrNetStream* stream, PrNetStreamEvent event) {
        if (event == PrNetStreamEvent_End)
            prNetStreamDestroy(stream);
    };
    prNetNullCreatePair(net, destroyOnEnd, nullptr, nullptr, &a, &b);
    prNetStreamDestroy(a);
    CHECK(prNetNullRun(net));
    prNetDestroy(net);
}

TEST_CASE("an end that is destroyed ends what the other reads, and delivers nothing more") {
    PrNet* net = prNetNullCreate(manualClock());
    Side first;
    Side second;
    PrNetStream* a = nullptr;
    PrNetStream* b = nullptr;
    prNetNullCreatePair(net, recordPair, &first, &second, &a, &b);
    prNetStreamWrite(a, prStringBytes("last words"));
    prNetStreamDestroy(a);
    prNetNullRun(net);
    CHECK(first.events.isEmpty());
    CHECK(second.events == "ORE");
    CHECK(second.read == "last words");
    prNetStreamDestroy(b);
    prNetDestroy(net);
}

TEST_CASE("net null: a traced stream reports what it writes and reads, and delivers the events of the stream it holds") {
    PrNet* net = prNetNullCreate(manualClock());
    PrNetStream* client = nullptr;
    PrNetStream* server = nullptr;
    prNetNullCreatePair(net, nullptr, nullptr, nullptr, &client, &server);
    String trace;
    PrNetTrace tracing{
        .bytes = [](void* PR_NULLABLE context, PrNetDirection direction, PrByteView bytes) {
            bool sent = direction == PrNetDirection_Sent;
            formatTo(*static_cast<String*>(context), "{}{} ", sent ? ">" : "<", prStringFromBytes(bytes));
        },
        .destroyed = [](void* PR_NULLABLE context) { static_cast<String*>(context)->append("end"); },
        .context = &trace,
    };
    PrNetStream* traced = prNetStreamTrace(client, &tracing);
    uint32_t readable = 0;
    prNetStreamSetEvent(traced, [](void* PR_NULLABLE context, PrNetStream*, PrNetStreamEvent event) {
        *static_cast<uint32_t*>(context) += event == PrNetStreamEvent_Readable ? 1 : 0;
    }, &readable);
    prNetStreamWrite(traced, prStringBytes("hello"));
    prNetNullRun(net);
    uint8_t buffer[16];
    CHECK(prNetStreamRead(server, buffer, sizeof(buffer)) == 5);
    prNetStreamWrite(server, prStringBytes("there"));
    prNetNullRun(net);
    CHECK(readable == 1);
    CHECK(prNetStreamRead(traced, buffer, sizeof(buffer)) == 5);
    CHECK(prNetStreamRead(traced, buffer, sizeof(buffer)) == 0);
    CHECK(trace == ">hello <there ");
    prNetStreamDestroy(traced);
    CHECK(trace == ">hello <there end");
    prNetStreamDestroy(server);
    prNetDestroy(net);
}
