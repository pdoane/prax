// Commands: an application's verbs, each named by an id, which its menus, its command palette, its key bindings and its
// automation run alike.
//
// A command's id is its identity: a keymap binds chords to ids, and every entry point that runs a command looks it up
// by id, so a verb behaves the same whichever entry point reached it. A command declares the arguments that it takes as
// a schema of fields, which a caller's JSON object is checked against before the command runs, and the result that it
// gives a caller that asks for one. The same schema describes a command to an automation client, a generated dialog and
// a palette.
//
// A run is a call (PrCommandCall). Most calls end when the command's function returns. A command that must wait, as for
// a frame to be drawn, defers its call and completes it later, and the caller hears of the end through its done
// function either way. A caller may cancel a call that has not ended.
//
// A registry is used from one thread at a time. Commands run, and calls complete, on that thread.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/json.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The commands of an application, looked up by id.
typedef struct PrCommandRegistry PrCommandRegistry;

// A run of a command, from its start until it ends.
typedef struct PrCommandCall PrCommandCall;

// A command of a registry, by its position in the order of registration. An index is valid until a command is removed.
typedef uint32_t PrCommandIndex;

// The index that a lookup returns when no command has the id.
enum { kPrCommandMissing = 0x7fffffff };

// ---------------------------------------------------------------------------------------------------------------------
// Schemas

// The kinds of JSON value that a field takes. An Integer is a number with no fraction. An Enum is a string that is one
// of the field's values.
enum {
    PrCommandValueKind_Bool,
    PrCommandValueKind_Integer,
    PrCommandValueKind_Number,
    PrCommandValueKind_String,
    PrCommandValueKind_Enum,
    PrCommandValueKind_Array,
    PrCommandValueKind_Object,
};
typedef uint8_t PrCommandValueKind;

// A field of a schema: a parameter of a command, a member of an object, an array's item, or a command's result. A
// parameter or a member has a name; an item and a result have none. The description is written for a caller that
// chooses the value, such as an automation client.
//
// An Enum lists its values. An Array has one field, its item. An Object has its members as its fields: a value has only
// those members, and every one that is required. An Object with no fields takes any object.
typedef struct PrCommandField PrCommandField;
struct PrCommandField {
    PrStringView name;
    PrCommandValueKind kind;
    bool required;
    PrStringView description;
    const PrStringView* PR_NULLABLE values;
    uint32_t valueCount;
    const PrCommandField* PR_NULLABLE fields;
    uint32_t fieldCount;
};

// Writes the JSON Schema (draft 2020-12) of the values that `field` takes to `writer`, as one value: its type, its
// description, an enum's values, an array's items, and an object's properties, which are all that it takes when it has
// any.
void prCommandFieldWriteSchema(const PrCommandField* field, PrJsonWriter* writer);

// Writes the JSON Schema of an object whose members are `fields`, as a command's arguments are, to `writer`.
void prCommandFieldsWriteSchema(const PrCommandField* PR_NULLABLE fields, uint32_t count, PrJsonWriter* writer);

// ---------------------------------------------------------------------------------------------------------------------
// Commands

// What a command is, apart from its arguments. Query, Input and Danger say what a run may do, which a caller that
// grants some callers less than others, such as an automation endpoint, checks; a command with none of them changes the
// application's state as a user's command does.
enum {
    PrCommandFlag_Hidden = 1u << 0,     // left out of the command palette; key bindings and callers still run it
    PrCommandFlag_Once = 1u << 1,       // a chord runs it once for each press, and not again as the held key repeats
    PrCommandFlag_Query = 1u << 2,      // reads and reports, and changes nothing
    PrCommandFlag_Input = 1u << 3,      // acts as the user's input does, such as a key or a click
    PrCommandFlag_Danger = 1u << 4,     // ends or harms what the user has, or reaches outside the application
    PrCommandFlag_Image = 1u << 5,      // its result is an image (prCommandCallImage)
    PrCommandFlag_Checkable = 1u << 6,  // its state's Checked says whether what it turns on or chooses is in effect
};
typedef uint8_t PrCommandFlags;

// The state of a command at the moment that an entry point asks.
enum {
    PrCommandStateFlag_Disabled = 1u << 0,  // the command cannot run; entry points show it faint
    PrCommandStateFlag_Checked = 1u << 1,   // the command toggles a setting that is on; menus show a check
};
typedef uint8_t PrCommandStateFlags;

// Runs a command's call, whose arguments the registry checked against the command's parameters.
typedef void (*PrCommandRunFn)(void* PR_NULLABLE context, PrCommandCall* call);

// Returns the command's state. A command without a state function is enabled and unchecked.
typedef PrCommandStateFlags (*PrCommandStateFn)(void* PR_NULLABLE context);

// A command. The registry copies the strings and the schemas.
typedef struct PrCommandDesc {
    PrStringView id;            // unique in the registry, such as "app.quit"
    PrStringView title;         // what a menu or the palette shows, such as "Quit"
    PrStringView category;      // the group that the palette shows beside the title, or empty

    // What the command does beyond what its title says, for a caller that cannot see the application, or empty.
    PrStringView description;

    PrCommandFlags flags;
    const PrCommandField* PR_NULLABLE params;
    uint32_t paramCount;

    // The JSON value that a run gives a caller that asks for a result, or null if it gives none.
    const PrCommandField* PR_NULLABLE result;

    // The command's functions, which receive `context`. `state` may be null.
    PrCommandRunFn run;
    PrCommandStateFn PR_NULLABLE state;
    void* PR_NULLABLE context;
} PrCommandDesc;

// Creates an empty registry, or frees one. A registry is freed with no call pending.
PrCommandRegistry* prCommandRegistryCreate(void);
void prCommandRegistryDestroy(PrCommandRegistry* PR_NULLABLE registry);

// Adds the command that `desc` describes, after the commands added before it. The id must not name a command of the
// registry already, and each field's name must be unique among its siblings.
void prCommandRegistryAdd(PrCommandRegistry* registry, const PrCommandDesc* desc);

// Removes the command whose id is `id`, which has no call pending. The commands after it move down one index. Returns
// false if no command has the id.
bool prCommandRegistryRemove(PrCommandRegistry* registry, PrStringView id);

// Returns a number that changes whenever a command is added or removed, so that a caller that lists the commands knows
// when to list them again.
uint64_t prCommandRegistryGeneration(const PrCommandRegistry* registry);

// Returns a number that changes whenever what an entry point shows of the commands may have changed: as the generation
// does, as a command that is not a Query runs or its deferred call ends, and as the application says that their states
// changed (prCommandRegistryStateChanged). An entry point that keeps what it showed, as a kept build does, shows it
// again when the number changes.
uint64_t prCommandRegistryStateGeneration(const PrCommandRegistry* registry);

// Says that the state of the registry's commands may have changed, as when the application's model changed what their
// state functions report.
void prCommandRegistryStateChanged(PrCommandRegistry* registry);

// Return the number of commands, and the command at `index` as it was added. The views of the command are valid until
// it is removed.
uint32_t prCommandRegistryCount(const PrCommandRegistry* registry);
PrCommandDesc prCommandRegistryCommand(const PrCommandRegistry* registry, PrCommandIndex index);

// Returns the index of the command whose id is `id`, or kPrCommandMissing.
PrCommandIndex prCommandRegistryFind(const PrCommandRegistry* registry, PrStringView id);

// Returns the state of the command at `index`, which its state function reports.
PrCommandStateFlags prCommandRegistryState(const PrCommandRegistry* registry, PrCommandIndex index);

// Returns the number that stands for the command `id` where a number names a command, as a native menu item's tag does:
// a hash of the id, which is never 0.
uint64_t prCommandTag(PrStringView id);

// Returns the index of the command whose tag (prCommandTag) is `tag`, or kPrCommandMissing.
PrCommandIndex prCommandRegistryFindTag(const PrCommandRegistry* registry, uint64_t tag);

// Returns true if an entry point that passes no arguments, such as a menu, a key binding or the palette, can run the
// command at `index`: it takes no required parameter.
bool prCommandRegistryIsDirect(const PrCommandRegistry* registry, PrCommandIndex index);

// Returns true if `title` and `category` match `query`, as a command palette filters commands. They match if each word
// of the query appears in one of them, in any case. An empty query matches every command.
bool prCommandMatches(PrStringView query, PrStringView title, PrStringView category);

// ---------------------------------------------------------------------------------------------------------------------
// Running

// How a call ended. `status` is Ok if the command ran and succeeded. Otherwise `message` says why in a sentence: the
// command does not exist (NotFound), is disabled (InvalidState), was given arguments that its parameters do not take
// (InvalidData), was cancelled (Cancelled), or failed with the status that it gave (prCommandCallFail). `result` is the
// JSON text of the result, `text` a text result, and `image` the PNG of an image result, each empty if the call gave
// none or the caller asked for none. The views are valid during the done function.
typedef struct PrCommandOutcome {
    PrStatus status;
    PrStringView message;
    PrStringView result;
    PrStringView text;
    PrByteView image;
} PrCommandOutcome;

// Hears that a call ended.
typedef void (*PrCommandDoneFn)(void* PR_NULLABLE context, const PrCommandOutcome* outcome);

// A request to run a command. `args` holds the arguments as the members of the object at `object`, or is null for a run
// with no arguments; it outlives the call. If `wantsResult`, the call keeps the command's result for the outcome.
// `done`, which may be null, hears how the call ended.
typedef struct PrCommandRequest {
    PrStringView id;
    const PrJson* PR_NULLABLE args;
    PrJsonValueIndex object;
    bool wantsResult;
    PrCommandDoneFn PR_NULLABLE done;
    void* PR_NULLABLE context;
} PrCommandRequest;

// Runs the command that the request names, if it exists, is enabled and takes the arguments. Returns the call if the
// command deferred it, which stays pending until it completes or the caller cancels it, or null if the call has ended:
// its done function has been called.
PrCommandCall* PR_NULLABLE prCommandRegistryRun(PrCommandRegistry* registry, const PrCommandRequest* request);

// Runs the command `id` as an entry point that passes no arguments and wants no result does, such as a menu, a key
// binding or a button. Returns how the call ended, or Ok for a call that the command deferred.
PrStatus prCommandRegistryRunDirect(PrCommandRegistry* registry, PrStringView id);

// Cancels a pending call. Its done function hears that it was cancelled, and the command's cancel function that it is
// to stop (prCommandCallDefer). The call is freed.
void prCommandCallCancel(PrCommandCall* call);

// ---------------------------------------------------------------------------------------------------------------------
// Inside a run

// Return the id of the command that the call runs, and the document of its arguments, which is null for a run with
// none.
PrStringView prCommandCallId(const PrCommandCall* call);
const PrJson* PR_NULLABLE prCommandCallArgs(const PrCommandCall* call);

// Returns the value of the argument `name` in the call's arguments document, or kPrJsonMissing if the run has no such
// argument. Arrays and objects are read from the document.
PrJsonValueIndex prCommandCallArg(const PrCommandCall* call, PrStringView name);

// Return the argument named `name`, or `fallback` if the run has no such argument. The registry checked each argument's
// kind before the run. A string is valid while the call lasts.
bool prCommandCallHas(const PrCommandCall* call, PrStringView name);
bool prCommandCallBool(const PrCommandCall* call, PrStringView name, bool fallback);
int64_t prCommandCallInteger(const PrCommandCall* call, PrStringView name, int64_t fallback);
double prCommandCallNumber(const PrCommandCall* call, PrStringView name, double fallback);
PrStringView prCommandCallString(const PrCommandCall* call, PrStringView name, PrStringView fallback);

// Returns the writer of the call's result, which the command writes one JSON value to, or null if the caller wants no
// result.
PrJsonWriter* PR_NULLABLE prCommandCallResult(PrCommandCall* call);

// Gives the call a text result, which a reader reads as it is, in place of a JSON result: text written for people and
// agents, as an outline. The call copies it. Nothing is kept if the caller wants no result.
void prCommandCallText(PrCommandCall* call, PrStringView text);

// Gives the call an image result, the PNG `png`, which the call copies. A command that gives one also writes a JSON
// result that says what the image shows, if the caller wants a result. Nothing is kept if the caller wants none.
void prCommandCallImage(PrCommandCall* call, PrByteView png);

// Ends the call as a failure, with a status other than Ok and a sentence that says why. A deferred call fails as it
// completes.
void prCommandCallFail(PrCommandCall* call, PrStatus status, PrStringView message);

// Called if the caller cancels a deferred call. The command stops what it waits for and forgets the call, which is
// freed after the function returns.
typedef void (*PrCommandCancelFn)(void* PR_NULLABLE context, PrCommandCall* call);

// Defers the call: it does not end as the run function returns, but when the command completes it. `cancel`, which may
// be null, hears if the caller cancels it first.
void prCommandCallDefer(PrCommandCall* call, PrCommandCancelFn PR_NULLABLE cancel, void* PR_NULLABLE context);

// Ends a deferred call with what the command gave it. The caller's done function is called, and the call is freed.
void prCommandCallComplete(PrCommandCall* call);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
