#include "pr/array.h"
#include "pr/byte_view.h"
#include "pr/command.h"
#include "pr/count_of.h"
#include "pr/json.h"
#include "pr/string.h"

#include "tools/harness/test.h"

extern "C" int prTestCommandCApi(void);

namespace pr_impl {

namespace {

// What the commands of a test did, and the call that a deferring command holds.
struct Log {
    Array<String> runs;
    bool disabled = false;
    bool checked = false;
    PrCommandCall* PR_NULLABLE held = nullptr;
    uint32_t cancelled = 0;
};

void record(void* PR_NULLABLE context, PrCommandCall* call) {
    Log* log = static_cast<Log*>(context);
    String run = "run";
    if (prCommandCallHas(call, "name"))
        formatTo(run, " {}", prCommandCallString(call, "name", ""));
    if (prCommandCallHas(call, "count"))
        formatTo(run, " {}", prCommandCallInteger(call, "count", 0));
    if (prCommandCallBool(call, "loud", false))
        run.append('!');
    log->runs.push(run);
    if (PrJsonWriter* result = prCommandCallResult(call))
        prJsonWriterNumber(result, double(log->runs.count()));
}

PrCommandStateFlags stateOf(void* PR_NULLABLE context) {
    const Log* log = static_cast<const Log*>(context);
    return PrCommandStateFlags((log->disabled ? PrCommandStateFlag_Disabled : 0) |
        (log->checked ? PrCommandStateFlag_Checked : 0));
}

const PrStringView kModes[] = {"fast", "slow"};
const PrCommandField kTag = {.kind = PrCommandValueKind_String};
const PrCommandField kOptions[] = {
    {.name = "mode", .kind = PrCommandValueKind_Enum, .required = true, .values = kModes, .valueCount = 2},
    {.name = "tags", .kind = PrCommandValueKind_Array, .fields = &kTag, .fieldCount = 1},
};
const PrCommandField kParams[] = {
    {.name = "name", .kind = PrCommandValueKind_String, .required = true, .description = "who to greet"},
    {.name = "count", .kind = PrCommandValueKind_Integer},
    {.name = "loud", .kind = PrCommandValueKind_Bool},
    {.name = "options", .kind = PrCommandValueKind_Object, .fields = kOptions, .fieldCount = 2},
    {.name = "extra", .kind = PrCommandValueKind_Object},
};
const PrCommandField kCountResult = {.kind = PrCommandValueKind_Integer, .description = "how many runs there were"};

// How a call ended, as its done function heard it.
struct Ended {
    uint32_t count = 0;
    PrStatus status = PrStatus_Ok;
    String message;
    String result;
    Array<uint8_t> image;
};

void hear(void* PR_NULLABLE context, const PrCommandOutcome* outcome) {
    Ended* ended = static_cast<Ended*>(context);
    ++ended->count;
    ended->status = outcome->status;
    ended->message = outcome->message;
    ended->result = outcome->result;
    ended->image.clear();
    ended->image.append(outcome->image);
}

// Runs `id` with the arguments that the JSON `text` holds, or none for null, and returns how the call ended.
Ended runWith(PrCommandRegistry* registry, const char* id, const char* PR_NULLABLE text, bool wantsResult = false) {
    PrJson* document = nullptr;
    if (text != nullptr) {
        document = prJsonCreate();
        REQUIRE(prJsonParse(document, text, nullptr));
    }
    Ended ended;
    PrCommandRequest request{
        .id = id,
        .args = document,
        .object = 0,
        .wantsResult = wantsResult,
        .done = hear,
        .context = &ended,
    };
    CHECK(prCommandRegistryRun(registry, &request) == nullptr);
    CHECK(ended.count == 1);
    prJsonDestroy(document);
    return ended;
}

PrCommandRegistry* greeter(Log& log) {
    PrCommandRegistry* registry = prCommandRegistryCreate();
    PrCommandDesc greet{
        .id = "app.greet",
        .params = kParams,
        .paramCount = countOf(kParams),
        .result = &kCountResult,
        .run = record,
        .state = stateOf,
        .context = &log,
    };
    prCommandRegistryAdd(registry, &greet);
    return registry;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("the public headers compile as C") {
    CHECK(prTestCommandCApi() == 0);
}

TEST_CASE("a registry keeps its commands in order, by id, with copies of what describes them") {
    Log log;
    PrCommandRegistry* registry = prCommandRegistryCreate();
    uint64_t generation = prCommandRegistryGeneration(registry);
    String id = "app.greet";
    String mode = "fast";
    PrStringView modes[] = {mode, "slow"};
    PrCommandField option = {.name = "mode", .kind = PrCommandValueKind_Enum, .values = modes, .valueCount = 2};
    PrCommandField params[] = {
        {.name = "name", .kind = PrCommandValueKind_String, .required = true, .description = "who to greet"},
        {.name = "options", .kind = PrCommandValueKind_Object, .fields = &option, .fieldCount = 1},
    };
    PrCommandDesc greet{
        .id = id,
        .title = "Greet",
        .category = "App",
        .params = params,
        .paramCount = 2,
        .result = &kCountResult,
        .run = record,
        .context = &log,
    };
    prCommandRegistryAdd(registry, &greet);
    id = "overwritten";
    mode = "overwritten";
    option.name = "overwritten";
    PrCommandDesc quit{
        .id = "app.quit",
        .title = "Quit",
        .flags = PrCommandFlag_Hidden | PrCommandFlag_Danger,
        .run = record,
        .state = stateOf,
        .context = &log,
    };
    prCommandRegistryAdd(registry, &quit);
    CHECK(prCommandRegistryGeneration(registry) != generation);
    REQUIRE(prCommandRegistryCount(registry) == 2);
    CHECK(prCommandRegistryFind(registry, "app.greet") == 0);
    CHECK(prCommandRegistryFind(registry, "app.quit") == 1);
    CHECK(prCommandRegistryFind(registry, "overwritten") == kPrCommandMissing);
    PrCommandDesc stored = prCommandRegistryCommand(registry, 0);
    CHECK(stored.title == "Greet");
    CHECK(stored.category == "App");
    REQUIRE(stored.paramCount == 2);
    CHECK(stored.params[0].name == "name");
    CHECK(stored.params[0].description == "who to greet");
    REQUIRE(stored.params[1].fieldCount == 1);
    CHECK(stored.params[1].fields[0].name == "mode");
    REQUIRE(stored.params[1].fields[0].valueCount == 2);
    CHECK(stored.params[1].fields[0].values[0] == "fast");
    REQUIRE(stored.result != nullptr);
    CHECK(stored.result->kind == PrCommandValueKind_Integer);
    CHECK(!prCommandRegistryIsDirect(registry, 0));
    CHECK(prCommandRegistryIsDirect(registry, 1));
    CHECK(prCommandRegistryCommand(registry, 1).flags == (PrCommandFlag_Hidden | PrCommandFlag_Danger));
    CHECK(prCommandRegistryState(registry, 0) == 0);
    log.checked = true;
    CHECK(prCommandRegistryState(registry, 1) == PrCommandStateFlag_Checked);

    generation = prCommandRegistryGeneration(registry);
    CHECK(prCommandRegistryRemove(registry, "app.greet"));
    CHECK_FALSE(prCommandRegistryRemove(registry, "app.greet"));
    CHECK(prCommandRegistryGeneration(registry) != generation);
    REQUIRE(prCommandRegistryCount(registry) == 1);
    CHECK(prCommandRegistryFind(registry, "app.quit") == 0);
    prCommandRegistryDestroy(registry);
}

TEST_CASE("a run checks its arguments against the schema, and a disabled command does not run") {
    Log log;
    PrCommandRegistry* registry = greeter(log);
    Ended ended = runWith(registry, "app.greet", "{\"name\": \"ada\", \"count\": 2, \"loud\": true}", true);
    CHECK(ended.status == PrStatus_Ok);
    CHECK(ended.result == "1");
    CHECK(runWith(registry, "app.greet", "{\"name\": \"bo\"}").result.isEmpty());
    CHECK(runWith(registry, "app.greet",
        "{\"name\": \"cy\", \"options\": {\"mode\": \"slow\", \"tags\": [\"a\", \"b\"]}, \"extra\": {\"any\": 1}}")
        .status == PrStatus_Ok);
    CHECK(log.runs == Array<String>({"run ada 2!", "run bo", "run cy"}));

    struct Refusal {
        const char* PR_NULLABLE args;
        const char* message;
    };
    const Refusal refusals[] = {
        {"{}", "The command app.greet needs the parameter \"name\"."},
        {nullptr, "The command app.greet needs the parameter \"name\"."},
        {"[1]", "The command app.greet takes its arguments as an object."},
        {"{\"name\": 1}", "The command app.greet was given the wrong kind of value for \"name\", which takes a string."},
        {
            "{\"name\": \"x\", \"count\": 1.5}",
            "The command app.greet was given the wrong kind of value for \"count\", which takes an integer.",
        },
        {"{\"name\": \"x\", \"color\": 1}", "The command app.greet has no parameter \"color\"."},
        {"{\"name\": \"x\", \"options\": {}}", "The command app.greet needs the parameter \"options.mode\"."},
        {
            "{\"name\": \"x\", \"options\": {\"mode\": \"warp\"}}",
            "The command app.greet was given the wrong kind of value for \"options.mode\", which takes one of \"fast\" "
                "or \"slow\".",
        },
        {
            "{\"name\": \"x\", \"options\": {\"mode\": \"fast\", \"tags\": [\"a\", 2]}}",
            "The command app.greet was given the wrong kind of value for \"options.tags[1]\", which takes a string.",
        },
        {
            "{\"name\": \"x\", \"options\": {\"mode\": \"fast\", \"size\": 2}}",
            "The command app.greet has no parameter \"options.size\".",
        },
    };
    for (const Refusal& refusal : refusals) {
        CAPTURE(refusal.message);
        Ended refused = runWith(registry, "app.greet", refusal.args);
        CHECK(refused.status == PrStatus_InvalidData);
        CHECK(refused.message == refusal.message);
    }
    Ended missing = runWith(registry, "app.missing", "{}");
    CHECK(missing.status == PrStatus_NotFound);
    CHECK(missing.message == "The command app.missing does not exist.");
    log.disabled = true;
    Ended disabled = runWith(registry, "app.greet", "{\"name\": \"ada\"}");
    CHECK(disabled.status == PrStatus_InvalidState);
    CHECK(disabled.message == "The command app.greet is disabled.");
    CHECK(log.runs.count() == 3);
    prCommandRegistryDestroy(registry);
}

TEST_CASE("an entry point runs a command with no arguments and wants no result") {
    Log log;
    PrCommandRegistry* registry = greeter(log);
    PrCommandDesc tick{.id = "app.tick", .run = record, .context = &log};
    prCommandRegistryAdd(registry, &tick);
    CHECK(prCommandRegistryRunDirect(registry, "app.tick") == PrStatus_Ok);
    CHECK(prCommandRegistryRunDirect(registry, "app.greet") == PrStatus_InvalidData);
    CHECK(prCommandRegistryRunDirect(registry, "app.none") == PrStatus_NotFound);
    CHECK(log.runs == Array<String>({"run"}));
    prCommandRegistryDestroy(registry);
}

TEST_CASE("the state generation changes as commands change, run, or the application says that their states changed") {
    Log log;
    PrCommandRegistry* registry = prCommandRegistryCreate();
    uint64_t state = prCommandRegistryStateGeneration(registry);
    PrCommandDesc flip{
        .id = "view.wrap",
        .flags = PrCommandFlag_Checkable,
        .run = [](void* PR_NULLABLE context, PrCommandCall*) {
            Log* log = static_cast<Log*>(context);
            log->checked = !log->checked;
        },
        .state = stateOf,
        .context = &log,
    };
    prCommandRegistryAdd(registry, &flip);
    PrCommandDesc ask{.id = "app.ask", .flags = PrCommandFlag_Query, .run = record, .context = &log};
    prCommandRegistryAdd(registry, &ask);
    CHECK(prCommandRegistryStateGeneration(registry) != state);

    // A query changes nothing, and a disabled command does not run.
    state = prCommandRegistryStateGeneration(registry);
    uint64_t generation = prCommandRegistryGeneration(registry);
    CHECK(prCommandRegistryRunDirect(registry, "app.ask") == PrStatus_Ok);
    CHECK(prCommandRegistryStateGeneration(registry) == state);
    CHECK(prCommandRegistryRunDirect(registry, "view.wrap") == PrStatus_Ok);
    CHECK(prCommandRegistryState(registry, 0) == PrCommandStateFlag_Checked);
    CHECK(prCommandRegistryStateGeneration(registry) != state);
    state = prCommandRegistryStateGeneration(registry);
    log.disabled = true;
    CHECK(prCommandRegistryRunDirect(registry, "view.wrap") == PrStatus_InvalidState);
    CHECK(prCommandRegistryStateGeneration(registry) == state);

    // The application's model changed what the state function reports.
    prCommandRegistryStateChanged(registry);
    CHECK(prCommandRegistryStateGeneration(registry) != state);
    CHECK(prCommandRegistryGeneration(registry) == generation);

    // A deferred call may change the state as it ends.
    PrCommandDesc hold{
        .id = "test.hold",
        .run = [](void* PR_NULLABLE context, PrCommandCall* call) {
            static_cast<Log*>(context)->held = call;
            prCommandCallDefer(call, nullptr, nullptr);
        },
        .context = &log,
    };
    prCommandRegistryAdd(registry, &hold);
    PrCommandRequest request{.id = "test.hold"};
    PrCommandCall* call = prCommandRegistryRun(registry, &request);
    REQUIRE(call != nullptr);
    state = prCommandRegistryStateGeneration(registry);
    prCommandCallComplete(call);
    CHECK(prCommandRegistryStateGeneration(registry) != state);
    prCommandRegistryDestroy(registry);
}

TEST_CASE("a command fails a call with a status and a sentence, and gives an image result") {
    PrCommandRegistry* registry = prCommandRegistryCreate();
    PrCommandDesc fail{
        .id = "app.fail",
        .run = [](void* PR_NULLABLE, PrCommandCall* call) {
            prCommandCallFail(call, PrStatus_NotSupported, "The window cannot be captured.");
        },
    };
    prCommandRegistryAdd(registry, &fail);
    PrCommandDesc shot{
        .id = "app.shot",
        .flags = PrCommandFlag_Image | PrCommandFlag_Query,
        .result = &kTag,
        .run = [](void* PR_NULLABLE, PrCommandCall* call) {
            const uint8_t png[] = {0x89, 'P', 'N', 'G'};
            prCommandCallImage(call, PrByteView{png, 4});
            if (PrJsonWriter* result = prCommandCallResult(call))
                prJsonWriterString(result, "a frame");
        },
    };
    prCommandRegistryAdd(registry, &shot);
    Ended failed = runWith(registry, "app.fail", nullptr, true);
    CHECK(failed.status == PrStatus_NotSupported);
    CHECK(failed.message == "The window cannot be captured.");
    CHECK(failed.result.isEmpty());
    Ended taken = runWith(registry, "app.shot", nullptr, true);
    CHECK(taken.status == PrStatus_Ok);
    CHECK(taken.result == "\"a frame\"");
    CHECK(taken.image.count() == 4);
    CHECK(runWith(registry, "app.shot", nullptr).image.isEmpty());
    prCommandRegistryDestroy(registry);
}

TEST_CASE("a deferred call ends when the command completes it, or when the caller cancels it") {
    Log log;
    PrCommandRegistry* registry = prCommandRegistryCreate();
    PrCommandDesc wait{
        .id = "test.hold",
        .run = [](void* PR_NULLABLE context, PrCommandCall* call) {
            Log* log = static_cast<Log*>(context);
            log->held = call;
            prCommandCallDefer(call, [](void* PR_NULLABLE context, PrCommandCall*) {
                Log* log = static_cast<Log*>(context);
                ++log->cancelled;
                log->held = nullptr;
            }, log);
        },
        .context = &log,
    };
    prCommandRegistryAdd(registry, &wait);
    PrCommandDesc now{
        .id = "app.now",
        .run = [](void* PR_NULLABLE, PrCommandCall* call) {
            prCommandCallDefer(call, nullptr, nullptr);
            prCommandCallComplete(call);
        },
    };
    prCommandRegistryAdd(registry, &now);

    Ended ended;
    PrCommandRequest request{.id = "test.hold", .wantsResult = true, .done = hear, .context = &ended};
    PrCommandCall* call = prCommandRegistryRun(registry, &request);
    REQUIRE(call != nullptr);
    CHECK(call == log.held);
    CHECK(prCommandCallId(call) == "test.hold");
    CHECK(ended.count == 0);
    prJsonWriterBool(prCommandCallResult(call), true);
    prCommandCallComplete(call);
    CHECK(ended.count == 1);
    CHECK(ended.status == PrStatus_Ok);
    CHECK(ended.result == "true");

    call = prCommandRegistryRun(registry, &request);
    REQUIRE(call != nullptr);
    prCommandCallCancel(call);
    CHECK(log.cancelled == 1);
    CHECK(log.held == nullptr);
    CHECK(ended.count == 2);
    CHECK(ended.status == PrStatus_Cancelled);
    CHECK(ended.message == "The command test.hold was cancelled.");

    call = prCommandRegistryRun(registry, &request);
    REQUIRE(call != nullptr);
    prCommandCallFail(call, PrStatus_Limit, "No frame came in time.");
    prCommandCallComplete(call);
    CHECK(ended.status == PrStatus_Limit);
    CHECK(ended.message == "No frame came in time.");

    PrCommandRequest immediate{.id = "app.now", .done = hear, .context = &ended};
    CHECK(prCommandRegistryRun(registry, &immediate) == nullptr);
    CHECK(ended.count == 4);
    CHECK(ended.status == PrStatus_Ok);
    prCommandRegistryDestroy(registry);
}

TEST_CASE("a palette's query matches each of its words in a title or a category") {
    CHECK(prCommandMatches("", "Open File", ""));
    CHECK(prCommandMatches("open", "Open File", ""));
    CHECK(prCommandMatches("FILE op", "Open File", ""));
    CHECK(prCommandMatches("view zoom", "Zoom In", "View"));
    CHECK_FALSE(prCommandMatches("open save", "Open File", ""));
}

TEST_CASE("a command's parameters are written as JSON Schema") {
    PrJsonWriter* writer = prJsonWriterCreate();
    prCommandFieldsWriteSchema(kParams, countOf(kParams), writer);
    CHECK(prJsonWriterText(writer) ==
        R"({"type":"object","properties":{)"
        R"("name":{"type":"string","description":"who to greet"},)"
        R"("count":{"type":"integer"},)"
        R"("loud":{"type":"boolean"},)"
        R"("options":{"type":"object","properties":{"mode":{"type":"string","enum":["fast","slow"]},)"
        R"("tags":{"type":"array","items":{"type":"string"}}},"required":["mode"],"additionalProperties":false},)"
        R"("extra":{"type":"object"}},"required":["name"],"additionalProperties":false})");
    prJsonWriterClear(writer);
    prCommandFieldsWriteSchema(nullptr, 0, writer);
    CHECK(prJsonWriterText(writer) == R"({"type":"object","additionalProperties":false})");
    prJsonWriterDestroy(writer);
}
