// Commands: an application's verbs, each named by an id.

#include "pr/command.h"

#include "pr/alloc.h"
#include "pr/arena.h"
#include "pr/ascii.h"
#include "pr/assert.h"
#include "pr/hash.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_ops.h"

namespace pr_impl {

namespace {

// A command, with copies of its strings and schemas in an arena of its own. Each command is allocated alone, so that it
// stays in place as the registry changes, while its calls are pending.
struct Command {
    Arena arena;
    PrCommandDesc desc;         // whose views and schemas are in `arena`
    uint64_t tag;               // prCommandTag of its id
    uint32_t pending;           // the calls of the command that are deferred
};

struct CommandRegistry {
    RawArray<Command*> commands;    // by PrCommandIndex
    uint64_t generation;
    uint64_t stateGeneration;
};

struct CommandCall {
    CommandRegistry* registry;
    Command* command;
    const PrJson* PR_NULLABLE args;
    PrJsonValueIndex object;
    PrJsonWriter* PR_NULLABLE result;   // if the caller wants a result
    PrRawString text;
    RawArray<uint8_t> image;
    PrStatus status;
    PrRawString message;
    PrCommandDoneFn PR_NULLABLE done;
    void* PR_NULLABLE context;

    // A deferred call ends when the command completes it. A call completed while its run function runs ends as the
    // function returns.
    bool deferred;
    bool running;
    bool completed;
    PrCommandCancelFn PR_NULLABLE cancel;
    void* PR_NULLABLE cancelContext;
};

PrStringView copy(Arena& arena, PrStringView text) {
    if (text.size == 0)
        return PrStringView{};
    char* bytes = arena.alloc<char>(uint32_t(text.size));
    prMemCopy(bytes, text.data, text.size);
    return PrStringView{bytes, text.size};
}

// Copies `count` fields, with their names, descriptions, values and fields, into `arena`.
const PrCommandField* PR_NULLABLE copyFields(Arena& arena, const PrCommandField* PR_NULLABLE fields, uint32_t count) {
    if (count == 0)
        return nullptr;
    PR_ASSERT(fields != nullptr);
    PrCommandField* copies = arena.alloc<PrCommandField>(count);
    for (uint32_t i = 0; i < count; ++i) {
        const PrCommandField& field = fields[i];
        for (uint32_t k = 0; k < i; ++k)
            PR_ASSERT(field.name.size == 0 || fields[k].name != field.name);
        PR_ASSERT(field.kind != PrCommandValueKind_Enum || field.valueCount != 0);
        PR_ASSERT(field.kind != PrCommandValueKind_Array || field.fieldCount == 1);
        PR_ASSERT(field.values != nullptr || field.valueCount == 0);
        PrStringView* values = nullptr;
        if (field.valueCount != 0) {
            values = arena.alloc<PrStringView>(field.valueCount);
            for (uint32_t v = 0; v < field.valueCount; ++v)
                values[v] = copy(arena, field.values[v]);
        }
        copies[i] = PrCommandField{
            .name = copy(arena, field.name),
            .kind = field.kind,
            .required = field.required,
            .description = copy(arena, field.description),
            .values = values,
            .valueCount = field.valueCount,
            .fields = copyFields(arena, field.fields, field.fieldCount),
            .fieldCount = field.fieldCount,
        };
    }
    return copies;
}

void freeCommand(Command* command) {
    PR_ASSERT(command->pending == 0);
    command->arena.reset();
    prMemoryFree(command);
}

// Appends to `out` what a value of `field` is, for a sentence that says what a field takes.
void describeKind(PrRawString* out, const PrCommandField& field) {
    switch (field.kind) {
        case PrCommandValueKind_Bool: prRawStringAppend(out, "a boolean"); break;
        case PrCommandValueKind_Integer: prRawStringAppend(out, "an integer"); break;
        case PrCommandValueKind_Number: prRawStringAppend(out, "a number"); break;
        case PrCommandValueKind_String: prRawStringAppend(out, "a string"); break;
        case PrCommandValueKind_Array: prRawStringAppend(out, "an array"); break;
        case PrCommandValueKind_Enum:
            prRawStringAppend(out, "one of ");
            for (uint32_t i = 0; i < field.valueCount; ++i) {
                if (i != 0)
                    prRawStringAppend(out, i + 1 == field.valueCount ? " or " : ", ");
                prRawStringAppend(out, "\"");
                prRawStringAppend(out, field.values[i]);
                prRawStringAppend(out, "\"");
            }
            break;
        default: prRawStringAppend(out, "an object"); break;
    }
}

// Returns the sentence "The command <id> <problem>.", or with `name` in quotes before the period if `name` is not the
// null view. The caller releases it.
PrRawString sentence(PrStringView id, PrStringView problem, PrStringView name = PrStringView{}) {
    PrRawString text = prRawStringCopy("The command ");
    prRawStringAppend(&text, id);
    prRawStringAppend(&text, " ");
    prRawStringAppend(&text, problem);
    if (name.data != nullptr) {
        prRawStringAppend(&text, " \"");
        prRawStringAppend(&text, name);
        prRawStringAppend(&text, "\"");
    }
    prRawStringAppend(&text, ".");
    return text;
}

// Returns true if the number `value` is an integer that an int64_t holds.
bool isInteger(double value) {
    return value == double(int64_t(value)) && value >= -9223372036854775808.0 && value < 9223372036854775808.0;
}

// Checks values against their fields, and says what the first mismatch is.
class Checker {
public:
    Checker(const PrJson* document, PrStringView id) : document_(document), id_(id) {}

    // Checks the members of the object `object` against `fields`. `path` names the object, or is empty for the
    // arguments.
    bool members(PrJsonValueIndex object, const PrCommandField* PR_NULLABLE fields, uint32_t count, PrStringView path) {
        for (PrJsonValueIndex i = prJsonFirst(document_, object); i != kPrJsonMissing;
                i = prJsonAfter(document_, object, i)) {
            PrStringView name = prJsonString(document_, i);
            PrRawString inner = join(path, name);
            const PrCommandField* field = find(fields, count, name);
            bool matches = field != nullptr;
            if (!matches)
                fail(prRawStringView(&inner), "has no parameter");
            else
                matches = value(prJsonNext(document_, i), *field, prRawStringView(&inner));
            prRawStringReset(&inner);
            if (!matches)
                return false;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const PrCommandField& field = fields[i];
            if (field.required && prJsonMember(document_, object, field.name) == kPrJsonMissing) {
                PrRawString inner = join(path, field.name);
                fail(prRawStringView(&inner), "needs the parameter");
                prRawStringReset(&inner);
                return false;
            }
        }
        return true;
    }

    // Takes the sentence that says what the mismatch is, after members returned false. The caller releases it.
    PrRawString takeMessage() {
        PrRawString taken = message;
        message = PrRawString{};
        return taken;
    }

private:
    // Checks the value `index` against `field`, which `path` names.
    bool value(PrJsonValueIndex index, const PrCommandField& field, PrStringView path) {
        PrJsonKind kind = prJsonKind(document_, index);
        bool matches = false;
        switch (field.kind) {
            case PrCommandValueKind_Bool: matches = kind == PrJsonKind_True || kind == PrJsonKind_False; break;
            case PrCommandValueKind_Integer:
                matches = kind == PrJsonKind_Number && isInteger(prJsonNumber(document_, index, 0.5));
                break;
            case PrCommandValueKind_Number: matches = kind == PrJsonKind_Number; break;
            case PrCommandValueKind_String: matches = kind == PrJsonKind_String; break;
            case PrCommandValueKind_Enum:
                if (kind == PrJsonKind_String) {
                    PrStringView text = prJsonString(document_, index);
                    for (uint32_t i = 0; i < field.valueCount && !matches; ++i)
                        matches = field.values[i] == text;
                }
                break;
            case PrCommandValueKind_Array: matches = kind == PrJsonKind_Array; break;
            default: matches = kind == PrJsonKind_Object; break;
        }
        if (!matches) {
            fail(path, "was given the wrong kind of value for");
            prRawStringTruncate(&message, prRawStringView(&message).size - 1);
            prRawStringAppend(&message, ", which takes ");
            describeKind(&message, field);
            prRawStringAppend(&message, ".");
            return false;
        }
        if (field.kind == PrCommandValueKind_Array) {
            uint32_t at = 0;
            for (PrJsonValueIndex i = prJsonFirst(document_, index); i != kPrJsonMissing;
                    i = prJsonAfter(document_, index, i), ++at) {
                PrRawString item = prRawStringCopy(path);
                prRawStringAppend(&item, "[");
                prRawStringAppendU64(&item, at, 10);
                prRawStringAppend(&item, "]");
                bool fits = value(i, field.fields[0], prRawStringView(&item));
                prRawStringReset(&item);
                if (!fits)
                    return false;
            }
        }
        if (field.kind == PrCommandValueKind_Object && field.fieldCount != 0)
            return members(index, field.fields, field.fieldCount, path);
        return true;
    }

    static const PrCommandField* PR_NULLABLE find(const PrCommandField* PR_NULLABLE fields, uint32_t count, PrStringView name) {
        for (uint32_t i = 0; i < count; ++i) {
            if (fields[i].name == name)
                return &fields[i];
        }
        return nullptr;
    }

    // Returns `name` within `path`, as "path.name", which the caller releases.
    static PrRawString join(PrStringView path, PrStringView name) {
        PrRawString joined = prRawStringCopy(path);
        if (path.size != 0)
            prRawStringAppend(&joined, ".");
        prRawStringAppend(&joined, name);
        return joined;
    }

    // Says that the command `problem`, the field that `path` names.
    void fail(PrStringView path, PrStringView problem) {
        prRawStringReset(&message);
        message = sentence(id_, problem, path);
    }

    const PrJson* document_;
    PrStringView id_;
    PrRawString message{};
};

// Notes that a command ran, or that its deferred call ended, which may have changed the state of the registry's
// commands unless it is a query.
void ranCommand(CommandRegistry* registry, const PrCommandDesc& desc) {
    if ((desc.flags & PrCommandFlag_Query) == 0)
        ++registry->stateGeneration;
}

// Ends `call`: tells its caller how it ended, and frees it.
void finish(CommandCall* call) {
    PrCommandOutcome outcome{.status = call->status, .message = prRawStringView(&call->message)};
    if (call->status == PrStatus_Ok && call->result != nullptr) {
        outcome.result = prJsonWriterText(call->result);
        outcome.text = prRawStringView(&call->text);
        outcome.image = PrByteView{call->image.data, call->image.count};
    }
    if (call->deferred) {
        --call->command->pending;
        ranCommand(call->registry, call->command->desc);
    }
    if (call->done != nullptr)
        call->done(call->context, &outcome);
    prJsonWriterDestroy(call->result);
    prRawStringReset(&call->text);
    call->image.reset();
    prRawStringReset(&call->message);
    prMemoryFree(call);
}

// Ends a call that never ran, with `status` and `message`, which it releases.
void refuse(const PrCommandRequest* request, PrStatus status, PrRawString message) {
    if (request->done != nullptr) {
        PrCommandOutcome outcome{.status = status, .message = prRawStringView(&message)};
        request->done(request->context, &outcome);
    }
    prRawStringReset(&message);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrCommandRegistry : CommandRegistry {};
struct PrCommandCall : CommandCall {};

void prCommandFieldWriteSchema(const PrCommandField* field, PrJsonWriter* writer) {
    prJsonWriterBeginObject(writer);
    prJsonWriterKey(writer, "type");
    switch (field->kind) {
        case PrCommandValueKind_Bool: prJsonWriterString(writer, "boolean"); break;
        case PrCommandValueKind_Integer: prJsonWriterString(writer, "integer"); break;
        case PrCommandValueKind_Number: prJsonWriterString(writer, "number"); break;
        case PrCommandValueKind_String: prJsonWriterString(writer, "string"); break;
        case PrCommandValueKind_Enum: prJsonWriterString(writer, "string"); break;
        case PrCommandValueKind_Array: prJsonWriterString(writer, "array"); break;
        default: prJsonWriterString(writer, "object"); break;
    }
    if (field->description.size != 0) {
        prJsonWriterKey(writer, "description");
        prJsonWriterString(writer, field->description);
    }
    if (field->kind == PrCommandValueKind_Enum) {
        prJsonWriterKey(writer, "enum");
        prJsonWriterBeginArray(writer);
        for (uint32_t i = 0; i < field->valueCount; ++i)
            prJsonWriterString(writer, field->values[i]);
        prJsonWriterEndArray(writer);
    }
    if (field->kind == PrCommandValueKind_Array) {
        prJsonWriterKey(writer, "items");
        prCommandFieldWriteSchema(&field->fields[0], writer);
    }
    if (field->kind == PrCommandValueKind_Object && field->fieldCount != 0) {
        prJsonWriterKey(writer, "properties");
        prJsonWriterBeginObject(writer);
        for (uint32_t i = 0; i < field->fieldCount; ++i) {
            prJsonWriterKey(writer, field->fields[i].name);
            prCommandFieldWriteSchema(&field->fields[i], writer);
        }
        prJsonWriterEndObject(writer);
        bool anyRequired = false;
        for (uint32_t i = 0; i < field->fieldCount; ++i)
            anyRequired = anyRequired || field->fields[i].required;
        if (anyRequired) {
            prJsonWriterKey(writer, "required");
            prJsonWriterBeginArray(writer);
            for (uint32_t i = 0; i < field->fieldCount; ++i) {
                if (field->fields[i].required)
                    prJsonWriterString(writer, field->fields[i].name);
            }
            prJsonWriterEndArray(writer);
        }
        prJsonWriterKey(writer, "additionalProperties");
        prJsonWriterBool(writer, false);
    }
    prJsonWriterEndObject(writer);
}

void prCommandFieldsWriteSchema(const PrCommandField* PR_NULLABLE fields, uint32_t count, PrJsonWriter* writer) {
    PR_ASSERT(fields != nullptr || count == 0);
    if (count == 0) {
        // An object that takes no members, as a command with no parameters takes.
        prJsonWriterBeginObject(writer);
        prJsonWriterKey(writer, "type");
        prJsonWriterString(writer, "object");
        prJsonWriterKey(writer, "additionalProperties");
        prJsonWriterBool(writer, false);
        prJsonWriterEndObject(writer);
        return;
    }
    PrCommandField object{.kind = PrCommandValueKind_Object, .fields = fields, .fieldCount = count};
    prCommandFieldWriteSchema(&object, writer);
}

PrCommandRegistry* prCommandRegistryCreate(void) {
    return allocZeroed<PrCommandRegistry>();
}

void prCommandRegistryDestroy(PrCommandRegistry* PR_NULLABLE registry) {
    if (registry == nullptr)
        return;
    for (Command* command : registry->commands)
        freeCommand(command);
    registry->commands.reset();
    prMemoryFree(registry);
}

void prCommandRegistryAdd(PrCommandRegistry* registry, const PrCommandDesc* desc) {
    PR_ASSERT(desc->id.size != 0 && prCommandRegistryFind(registry, desc->id) == kPrCommandMissing);
    PR_ASSERT(desc->params != nullptr || desc->paramCount == 0);
    PR_ASSERT(desc->run != nullptr);
    Command* command = allocZeroed<Command>();
    Arena& arena = command->arena;
    PrCommandDesc& stored = command->desc;
    stored = *desc;
    stored.id = copy(arena, desc->id);
    stored.title = copy(arena, desc->title);
    stored.category = copy(arena, desc->category);
    stored.description = copy(arena, desc->description);
    stored.params = copyFields(arena, desc->params, desc->paramCount);
    stored.result = copyFields(arena, desc->result, desc->result != nullptr ? 1 : 0);
    command->tag = prCommandTag(desc->id);
    registry->commands.push(command);
    ++registry->generation;
    ++registry->stateGeneration;
}

bool prCommandRegistryRemove(PrCommandRegistry* registry, PrStringView id) {
    PrCommandIndex index = prCommandRegistryFind(registry, id);
    if (index == kPrCommandMissing)
        return false;
    freeCommand(registry->commands.data[index]);
    registry->commands.erase(index);
    ++registry->generation;
    ++registry->stateGeneration;
    return true;
}

uint64_t prCommandRegistryGeneration(const PrCommandRegistry* registry) {
    return registry->generation;
}

uint64_t prCommandRegistryStateGeneration(const PrCommandRegistry* registry) {
    return registry->stateGeneration;
}

void prCommandRegistryStateChanged(PrCommandRegistry* registry) {
    ++registry->stateGeneration;
}

uint32_t prCommandRegistryCount(const PrCommandRegistry* registry) {
    return registry->commands.count;
}

PrCommandDesc prCommandRegistryCommand(const PrCommandRegistry* registry, PrCommandIndex index) {
    return registry->commands.data[index]->desc;
}

PrCommandIndex prCommandRegistryFind(const PrCommandRegistry* registry, PrStringView id) {
    for (uint32_t i = 0; i < registry->commands.count; ++i) {
        if (registry->commands.data[i]->desc.id == id)
            return i;
    }
    return kPrCommandMissing;
}

PrCommandStateFlags prCommandRegistryState(const PrCommandRegistry* registry, PrCommandIndex index) {
    const PrCommandDesc& desc = registry->commands.data[index]->desc;
    return desc.state != nullptr ? desc.state(desc.context) : 0;
}

uint64_t prCommandTag(PrStringView id) {
    uint64_t tag = prHashString(id, 0);
    return tag != 0 ? tag : 1;
}

PrCommandIndex prCommandRegistryFindTag(const PrCommandRegistry* registry, uint64_t tag) {
    for (uint32_t i = 0; i < registry->commands.count; ++i) {
        if (registry->commands.data[i]->tag == tag)
            return i;
    }
    return kPrCommandMissing;
}

bool prCommandRegistryIsDirect(const PrCommandRegistry* registry, PrCommandIndex index) {
    const PrCommandDesc& desc = registry->commands.data[index]->desc;
    for (uint32_t i = 0; i < desc.paramCount; ++i) {
        if (desc.params[i].required)
            return false;
    }
    return true;
}

bool prCommandMatches(PrStringView query, PrStringView title, PrStringView category) {
    size_t at = 0;
    while (at < query.size) {
        while (at < query.size && query.data[at] == ' ')
            ++at;
        size_t end = at;
        while (end < query.size && query.data[end] != ' ')
            ++end;
        PrStringView word = prStringSlice(query, at, end - at);
        if (word.size != 0 && !prAsciiContainsFold(title, word) && !prAsciiContainsFold(category, word))
            return false;
        at = end;
    }
    return true;
}

PrCommandCall* PR_NULLABLE prCommandRegistryRun(PrCommandRegistry* registry, const PrCommandRequest* request) {
    PrCommandIndex index = prCommandRegistryFind(registry, request->id);
    if (index == kPrCommandMissing) {
        refuse(request, PrStatus_NotFound, sentence(request->id, "does not exist"));
        return nullptr;
    }
    if ((prCommandRegistryState(registry, index) & PrCommandStateFlag_Disabled) != 0) {
        refuse(request, PrStatus_InvalidState, sentence(request->id, "is disabled"));
        return nullptr;
    }
    Command* command = registry->commands.data[index];
    const PrCommandDesc& desc = command->desc;
    if (request->args != nullptr) {
        Checker checker(request->args, desc.id);
        if (prJsonKind(request->args, request->object) != PrJsonKind_Object) {
            refuse(request, PrStatus_InvalidData, sentence(request->id, "takes its arguments as an object"));
            return nullptr;
        }
        if (!checker.members(request->object, desc.params, desc.paramCount, {})) {
            refuse(request, PrStatus_InvalidData, checker.takeMessage());
            return nullptr;
        }
    } else {
        for (uint32_t i = 0; i < desc.paramCount; ++i) {
            if (desc.params[i].required) {
                refuse(request, PrStatus_InvalidData,
                    sentence(request->id, "needs the parameter", desc.params[i].name));
                return nullptr;
            }
        }
    }

    PrCommandCall* call = allocZeroed<PrCommandCall>();
    call->registry = registry;
    call->command = command;
    call->args = request->args;
    call->object = request->object;
    call->result = request->wantsResult ? prJsonWriterCreate() : nullptr;
    call->done = request->done;
    call->context = request->context;
    call->running = true;
    desc.run(desc.context, call);
    call->running = false;
    ranCommand(registry, desc);
    if (call->deferred && !call->completed)
        return call;
    finish(call);
    return nullptr;
}

PrStatus prCommandRegistryRunDirect(PrCommandRegistry* registry, PrStringView id) {
    PrStatus status = PrStatus_Ok;
    PrCommandRequest request{
        .id = id,
        .done = [](void* PR_NULLABLE context, const PrCommandOutcome* outcome) {
            *static_cast<PrStatus*>(context) = outcome->status;
        },
        .context = &status,
    };
    prCommandRegistryRun(registry, &request);
    return status;
}

void prCommandCallCancel(PrCommandCall* call) {
    PR_ASSERT(call->deferred && !call->running);
    if (call->cancel != nullptr)
        call->cancel(call->cancelContext, call);
    call->status = PrStatus_Cancelled;
    prRawStringReset(&call->message);
    call->message = sentence(call->command->desc.id, "was cancelled");
    finish(call);
}

PrStringView prCommandCallId(const PrCommandCall* call) {
    return call->command->desc.id;
}

const PrJson* PR_NULLABLE prCommandCallArgs(const PrCommandCall* call) {
    return call->args;
}

PrJsonValueIndex prCommandCallArg(const PrCommandCall* call, PrStringView name) {
    if (call->args == nullptr)
        return kPrJsonMissing;
    return prJsonMember(call->args, call->object, name);
}

bool prCommandCallHas(const PrCommandCall* call, PrStringView name) {
    return prCommandCallArg(call, name) != kPrJsonMissing;
}

bool prCommandCallBool(const PrCommandCall* call, PrStringView name, bool fallback) {
    PrJsonValueIndex value = prCommandCallArg(call, name);
    if (value == kPrJsonMissing)
        return fallback;
    PrJsonKind kind = prJsonKind(call->args, value);
    return kind == PrJsonKind_True || (kind != PrJsonKind_False && fallback);
}

int64_t prCommandCallInteger(const PrCommandCall* call, PrStringView name, int64_t fallback) {
    PrJsonValueIndex value = prCommandCallArg(call, name);
    if (value == kPrJsonMissing || prJsonKind(call->args, value) != PrJsonKind_Number)
        return fallback;
    double number = prJsonNumber(call->args, value, 0.5);
    return isInteger(number) ? int64_t(number) : fallback;
}

double prCommandCallNumber(const PrCommandCall* call, PrStringView name, double fallback) {
    PrJsonValueIndex value = prCommandCallArg(call, name);
    if (value == kPrJsonMissing || prJsonKind(call->args, value) != PrJsonKind_Number)
        return fallback;
    return prJsonNumber(call->args, value, fallback);
}

PrStringView prCommandCallString(const PrCommandCall* call, PrStringView name, PrStringView fallback) {
    PrJsonValueIndex value = prCommandCallArg(call, name);
    if (value == kPrJsonMissing || prJsonKind(call->args, value) != PrJsonKind_String)
        return fallback;
    return prJsonString(call->args, value);
}

PrJsonWriter* PR_NULLABLE prCommandCallResult(PrCommandCall* call) {
    return call->result;
}

void prCommandCallText(PrCommandCall* call, PrStringView text) {
    if (call->result != nullptr)
        prRawStringReplace(&call->text, text);
}

void prCommandCallImage(PrCommandCall* call, PrByteView png) {
    PR_ASSERT((call->command->desc.flags & PrCommandFlag_Image) != 0);
    if (call->result == nullptr)
        return;
    call->image.clear();
    call->image.append(png.data, uint32_t(png.size));
}

void prCommandCallFail(PrCommandCall* call, PrStatus status, PrStringView message) {
    PR_ASSERT(status != PrStatus_Ok && !call->completed);
    call->status = status;
    prRawStringReplace(&call->message, message);
}

void prCommandCallDefer(PrCommandCall* call, PrCommandCancelFn PR_NULLABLE cancel, void* PR_NULLABLE context) {
    PR_ASSERT(call->running && !call->deferred);
    call->deferred = true;
    call->cancel = cancel;
    call->cancelContext = context;
    ++call->command->pending;
}

void prCommandCallComplete(PrCommandCall* call) {
    PR_ASSERT(call->deferred && !call->completed);
    call->completed = true;
    if (!call->running)
        finish(call);
}
