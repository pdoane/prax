// The interpreter and the operations of the language that it and the builtins share: conversions, properties through
// prototypes and accessors, equality, calls and construction. An operation that can throw returns false with the
// exception pending in its heap.
//
// ecma262 - https://tc39.es/ecma262/

#pragma once

#include "js/src/js_compiler.h"
#include "js/src/js_heap.h"
#include "js/src/js_object.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A running call of script: where its registers start, and what it reads its arguments from.
struct JsFrame {
    JsRealm* realm;
    JsCode* code;
    JsFunctionObject* PR_NULLABLE callee;
    JsEnvironment* PR_NULLABLE environment;
    uint32_t base;
    const PrJsValue* PR_NULLABLE args;
    uint32_t argc;
    uint32_t pc;                             // where it starts: 0, or where a generator resumes
    JsInternalObject* PR_NULLABLE generator; // the generator that runs it
    bool suspended;                          // a generator's frame that ended in a yield, not a return
    bool awaiting;                           // a suspended frame that awaits, not one that yields
};

// A call of script that runs in its caller's chain of handlers (below).
struct JsActivation;

// The state of an execution that its handlers share, besides their arguments: the frame that it runs, where its result
// goes, and the code. `ok` is false once it ends with an exception pending.
struct JsExecution {
    JsFrame* frame;
    PrJsValue* out;
    JsRealm* realm;
    JsCode* code;
    uint32_t mark;              // the scope's count that its safepoints and its end restore, past any async state it
                                // keeps (AsyncStart)
    bool strict;
    bool ok;
    const JsInstruction* PR_NULLABLE raising;   // the instruction whose exception the raise instruction handles

    // The execution that a native call made from, for an execution without an activation, whose caller the activation
    // names, and the instruction that this one runs, from which a call into script, explicit or not, as a getter's,
    // goes, which a stack trace reads (jsErrorCaptureStack).
    JsExecution* PR_NULLABLE parent;
    const JsInstruction* PR_NULLABLE at;

    // The activation that runs the execution in its caller's chain of handlers, or null for an execution that a native
    // call began, whose end returns to that call.
    JsActivation* PR_NULLABLE activation;

    // When a loop calls the handlers in place of tail calls, the execution that the loop runs, its root, holds what the
    // next handler takes between instructions: the execution, the registers and the environment of the call that runs
    // it.
    JsExecution* root;
    JsExecution* current;
    PrJsValue* registers;
    JsEnvironment* PR_NULLABLE environment;
};

// The most calls that run in their callers' chains at once, past which a call throws a RangeError.
constexpr uint32_t kJsMaxActivations = 1u << 14;

// A call of script that runs in its caller's chain of handlers (opCall): its frame and its execution, and where the
// caller continues once it returns. The heap keeps the activations in a stack of their own, which never moves.
struct JsActivation {
    JsFrame frame;
    JsExecution execution;
    const JsInstruction* returnIp;      // the instruction after the call
    PrJsValue* callerRegisters;
    JsEnvironment* PR_NULLABLE callerEnvironment;
    JsExecution* caller;
};

// The handler of an op. An op of JsOp_Count, which holds another instruction's operands, has one that fails.
JsOpHandler jsOpHandler(JsOp op);

// A call of a native function: its receiver, its arguments, and where its result goes.
struct JsCallInfo {
    JsHeap* heap;
    JsRealm* realm;
    JsNativeObject* callee;
    PrJsValue receiver;
    const PrJsValue* PR_NULLABLE args;
    uint32_t argc;
    bool construct;             // called by new, with newTarget the constructor that new names
    PrJsValue newTarget;
    PrJsValue result;
    JsObject* PR_NULLABLE thisWrapper;  // the wrapper whose handle prJsCallThisHandle gave, or null until it gives one
};

// The call's argument `index`, or undefined past the last.
inline PrJsValue jsArg(const JsCallInfo* call, uint32_t index) {
    return index < call->argc ? call->args[index] : kJsUndefined;
}

// Throws an error of `kind` with `message`, and returns false.
bool jsThrow(JsRealm* realm, PrJsErrorKind kind, PrStringView message);

// Runs `body` as a level of recursion that is no call, as a bound function's call of its target, a proxy's forward to
// its target or JSON's descent into a nested value is, and returns what it returns. The level counts among the running
// calls while it lasts (JsHeap::depth), so that the checks within it measure the native stack from the outermost level,
// even one that the host began with no call running. Throws a RangeError instead where the native stack is exhausted
// (jsStackExhausted).
template <typename Body>
bool jsStackLevel(JsRealm* realm, Body body) {
    JsHeap* heap = realm->heap;
    if (jsStackExhausted(heap))
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    ++heap->depth;
    bool ok = body();
    --heap->depth;
    return ok;
}

// Gives an error its stack, which Error.prototype.stack reads (tc39/proposal-error-stack-accessor): its name and
// message, and then a line for each frame of script that runs, innermost first, with the function and the script's name
// and line. The innermost frame is at `top`, or at the call that it is making if `top` is null.
void jsErrorCaptureStack(JsHeap* heap, JsObject* error, const JsInstruction* PR_NULLABLE top);

// Gives an object the stack that jsErrorCaptureStack gives an error, under the line `header` that names it, and with it
// [[ErrorData]] (jsHasErrorData).
void jsDefineStack(JsHeap* heap, JsObject* object, PrStringView header, const JsInstruction* PR_NULLABLE top);

// The stack that an object keeps (jsDefineStack), or null, and the stack that it is given, as a copy that
// deserialization makes keeps its original's.
const JsString* PR_NULLABLE jsObjectStack(JsHeap* heap, const JsObject* object);
void jsSetStack(JsHeap* heap, JsObject* object, JsString* stack);

// Records where an error was made (prJsErrorLocation), and the location that it keeps, "<line>:<name>", or null.
void jsSetLocation(JsHeap* heap, JsObject* error, const JsString* PR_NULLABLE name, uint32_t line);
const JsString* PR_NULLABLE jsLocation(JsHeap* heap, const JsObject* error);

// Throws an error as jsThrow does, made at a line of a script named `name`, as a SyntaxError of a script that does not
// compile is.
bool jsThrowAt(JsRealm* realm, PrJsErrorKind kind, PrStringView message, const JsString* PR_NULLABLE name, uint32_t line);

// Throws the error of source text that did not compile, whose message names its line, as jsThrowAt does, and frees its
// message. Returns false.
bool jsThrowSourceError(JsRealm* realm, JsSourceError* error, const JsString* PR_NULLABLE name);

// Returns true if an object has [[ErrorData]]: an Error, or a host's exception that has a stack, as a DOMException
// does.
bool jsHasErrorData(JsHeap* heap, const JsObject* object);

// Throws `value`, and returns false.
bool jsThrowValue(JsHeap* heap, PrJsValue value);

// Asks the heap's interrupt function whether to stop script, and if so throws the exception that stops it. Returns
// false if it threw.
bool jsAskInterrupt(JsRealm* realm);

// Asks the heap's interrupt function at intervals (jsAskInterrupt). Script asks at its safepoints, and a builtin that
// loops asks at each step, so the check between the intervals is inline. Returns false if it threw.
inline bool jsCheckInterrupt(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    if (heap->interruptFn == nullptr || --heap->interruptCountdown != 0)
        return true;
    return jsAskInterrupt(realm);
}

// Throws the exception that stops script, which no handler of script takes, as an interrupt does. Returns false.
bool jsTerminate(JsRealm* realm);

// ---------------------------------------------------------------------------------------------------------------------
// Conversions

// The type that ToPrimitive (ecma262/#sec-toprimitive) prefers: none, which a Date takes as a string and any other
// object as a number, a number, or a string.
enum {
    JsHint_Default,
    JsHint_Number,
    JsHint_String,
};
typedef uint8_t JsHint;

// ToBoolean (ecma262/#sec-toboolean), ToNumber (ecma262/#sec-tonumber), ToString (ecma262/#sec-tostring), ToObject
// (ecma262/#sec-toobject) and ToPrimitive (ecma262/#sec-toprimitive). The abstract operations of the same names, which
// convert as the language does.
bool jsToBoolean(PrJsValue value);
bool jsToNumber(JsRealm* realm, PrJsValue value, double* out);
bool jsToString(JsRealm* realm, PrJsValue value, JsString* PR_NULLABLE* PR_NONNULL out);
bool jsToObject(JsRealm* realm, PrJsValue value, JsObject* PR_NULLABLE* PR_NONNULL out);
bool jsToPrimitive(JsRealm* realm, PrJsValue value, JsHint hint, PrJsValue* out);

// ToNumeric (ecma262/#sec-tonumeric): a number, or a BigInt.
bool jsToNumeric(JsRealm* realm, PrJsValue value, PrJsValue* out);

// OrdinaryToPrimitive (ecma262/#sec-ordinarytoprimitive): an object's valueOf and toString, in the order that a hint of
// string or not asks.
bool jsOrdinaryToPrimitive(JsRealm* realm, PrJsValue object, bool preferString, PrJsValue* out);

// GetMethod (ecma262/#sec-getmethod): a value's property `key`, which must be a function, or undefined if it is
// undefined or null.
bool jsGetMethod(JsRealm* realm, PrJsValue value, JsKey key, PrJsValue* out);

// ToPropertyKey (ecma262/#sec-topropertykey), ToInt32 (ecma262/#sec-toint32) and ToIntegerOrInfinity
// (ecma262/#sec-tointegerorinfinity). The abstract operations of the same names, which convert as the language does.
bool jsToPropertyKey(JsRealm* realm, PrJsValue value, JsKey* out);
bool jsToInt32(JsRealm* realm, PrJsValue value, int32_t* out);
double jsToIntegerOrInfinity(double value);

// ToIndex (ecma262/#sec-toindex): an integer from 0 to 2^53 - 1, or a RangeError. Undefined is 0.
bool jsToIndex(JsRealm* realm, PrJsValue value, double* out);

// ToUint32 (ecma262/#sec-touint32) of a number: its integer part, modulo 2^32.
uint32_t jsNumberToUint32(double number);

// The string of a number, as Number.prototype.toString (ecma262/#sec-number.prototype.tostring) gives it in radix 10.
JsString* jsNumberToString(JsHeap* heap, double value);

// StringToNumber (ecma262/#sec-stringtonumber). The number that a string's text denotes, as ToNumber
// (ecma262/#sec-tonumber) reads it, or NaN.
double jsStringToNumber(const JsString* string);

// The typeof of a value (ecma262/#sec-typeof-operator).
JsString* jsTypeof(JsHeap* heap, PrJsValue value);

// The comparisons of ===, Object.is (ecma262/#sec-object.is), SameValueZero (ecma262/#sec-samevaluezero) and ==.
bool jsStrictEquals(PrJsValue a, PrJsValue b);
bool jsSameValue(PrJsValue a, PrJsValue b);
bool jsSameValueZero(PrJsValue a, PrJsValue b);
bool jsLooseEquals(JsRealm* realm, PrJsValue a, PrJsValue b, bool* out);

// ---------------------------------------------------------------------------------------------------------------------
// Internal methods
//
// The essential internal methods of objects, which an ordinary object implements with its own properties, and an exotic
// object as its kind does: an array's length, a String object's code units, a host collection's indices, and a proxy's
// traps. Each returns false with an exception pending, and otherwise writes its answer.

// The fields of a property descriptor, the specification type, that it has.
enum {
    JsDescriptorField_Value = 1 << 0,
    JsDescriptorField_Writable = 1 << 1,
    JsDescriptorField_Get = 1 << 2,
    JsDescriptorField_Set = 1 << 3,
    JsDescriptorField_Enumerable = 1 << 4,
    JsDescriptorField_Configurable = 1 << 5,
};
typedef uint8_t JsDescriptorFields;

// A property descriptor, whose fields are each present or absent. A property that does not exist has none.
struct JsDescriptor {
    JsDescriptorFields fields;
    bool writable;
    bool enumerable;
    bool configurable;
    PrJsValue value;
    PrJsValue get;
    PrJsValue set;

    bool has(JsDescriptorFields field) const {
        return (fields & field) != 0;
    }
    bool isAccessor() const {
        return (fields & (JsDescriptorField_Get | JsDescriptorField_Set)) != 0;
    }
    bool isData() const {
        return (fields & (JsDescriptorField_Value | JsDescriptorField_Writable)) != 0;
    }
};

// The essential internal methods (ecma262/#sec-object-internal-methods-and-internal-slots) [[GetPrototypeOf]],
// [[SetPrototypeOf]], [[IsExtensible]] and [[PreventExtensions]]. `done` says whether the object took the change.
bool jsGetPrototypeOf(JsRealm* realm, JsObject* object, JsObject* PR_NULLABLE* PR_NONNULL out);
bool jsSetPrototypeOf(JsRealm* realm, JsObject* object, JsObject* PR_NULLABLE proto, bool* done);
bool jsIsExtensible(JsRealm* realm, JsObject* object, bool* out);
bool jsPreventExtensions(JsRealm* realm, JsObject* object, bool* done);

// [[GetOwnProperty]]: the descriptor of an own property, with no fields if there is none.
bool jsGetOwnProperty(JsRealm* realm, JsObject* object, JsKey key, JsDescriptor* out);

// [[DefineOwnProperty]]: defines or changes an own property as the descriptor says. `done` is false if the object
// refused, as it does a property that cannot be redefined.
bool jsDefineOwnProperty(JsRealm* realm, JsObject* object, JsKey key, const JsDescriptor& descriptor, bool* done);

// DefinePropertyOrThrow (ecma262/#sec-definepropertyorthrow): [[DefineOwnProperty]], with a TypeError if the object
// refuses the definition.
bool jsDefinePropertyOrThrow(JsRealm* realm, JsObject* object, JsKey key, const JsDescriptor& descriptor);

// How far SetIntegrityLevel (ecma262/#sec-setintegritylevel) fixes an object: no more properties, and then none
// removed, and then none written.
enum {
    JsIntegrityLevel_NonExtensible,
    JsIntegrityLevel_Sealed,
    JsIntegrityLevel_Frozen,
};
typedef uint8_t JsIntegrityLevel;

// SetIntegrityLevel (ecma262/#sec-setintegritylevel), of which JsIntegrityLevel_NonExtensible is PreventExtensions
// alone. Throws a TypeError if the object refuses.
bool jsSetIntegrityLevel(JsRealm* realm, JsObject* object, JsIntegrityLevel level);

// [[OwnPropertyKeys]]: the keys of the own properties, in the order that the language lists them.
bool jsOwnPropertyKeys(JsRealm* realm, JsObject* object, RawArray<JsKey>* out);

// IsCompatiblePropertyDescriptor (ecma262/#sec-iscompatiblepropertydescriptor): whether an object that is `extensible`,
// whose property is `current`, which has no fields for none, may take `descriptor`, as
// ValidateAndApplyPropertyDescriptor (ecma262/#sec-validateandapplypropertydescriptor) checks.
bool jsIsCompatiblePropertyDescriptor(bool extensible, const JsDescriptor& descriptor, const JsDescriptor& current);

// ToPropertyDescriptor (ecma262/#sec-topropertydescriptor) and FromPropertyDescriptor
// (ecma262/#sec-frompropertydescriptor): a descriptor of an object's fields, and an object of a descriptor's, which is
// undefined for one with no fields.
bool jsToPropertyDescriptor(JsRealm* realm, PrJsValue value, JsDescriptor* out);
PrJsValue jsFromPropertyDescriptor(JsRealm* realm, const JsDescriptor& descriptor);

// IsArray (ecma262/#sec-isarray): true for an array, or a proxy whose target is one. A revoked proxy throws.
bool jsIsArray(JsRealm* realm, PrJsValue value, bool* out);

// The own keys of `object` that `filter` asks for, through [[OwnPropertyKeys]], and for an enumerable filter
// [[GetOwnProperty]], as EnumerableOwnProperties (ecma262/#sec-enumerableownproperties) does.
bool jsOwnKeysFiltered(JsRealm* realm, JsObject* object, JsKeyFilter filter, RawArray<JsKey>* out);

// ---------------------------------------------------------------------------------------------------------------------
// Properties

// GetV (ecma262/#sec-getv): reads property `key` of `base`, which may be a primitive, with `base` as the receiver of a
// getter. The value is in the current scope, so that it lives while the caller runs script that may delete or replace
// the property.
bool jsGet(JsRealm* realm, PrJsValue base, JsKey key, PrJsValue* out);

// Reads property `key` from the object `start` and its prototypes with `receiver` as a getter's receiver, as super's
// properties are read. The value is in the current scope, as jsGet's is.
bool jsGetFrom(JsRealm* realm, JsObject* PR_NULLABLE start, JsKey key, PrJsValue receiver, PrJsValue* out);

// Writes property `key` of `base`, as PutValue (ecma262/#sec-putvalue) writes a property reference. A failed write
// throws in strict code and is ignored otherwise.
bool jsSet(JsRealm* realm, PrJsValue base, JsKey key, PrJsValue value, bool strict);

// [[Set]] of the object `start`: writes property `key` as OrdinarySet (ecma262/#sec-ordinaryset) does, with `receiver`
// as a setter's receiver and the object that takes a data property. `done` is false if the write was refused.
bool jsSetOrdinary(JsRealm* realm, JsObject* PR_NULLABLE start, JsKey key, PrJsValue value, PrJsValue receiver, bool* done);

// Writes property `key` as jsSetOrdinary does, as super's properties are written, and throws for a refused write in
// strict code.
bool jsSetOn(JsRealm* realm, JsObject* PR_NULLABLE start, JsKey key, PrJsValue value, PrJsValue receiver, bool strict);

// HasProperty (ecma262/#sec-hasproperty). Asks whether an object or its prototypes has property `key`, and deletes an
// own property, as in and delete do.
bool jsHasProperty(JsRealm* realm, JsObject* object, JsKey key, bool* out);
bool jsDeleteProperty(JsRealm* realm, JsObject* object, JsKey key, bool strict, bool* out);

// Reads and writes a property by name, for builtins.
bool jsGetNamed(JsRealm* realm, PrJsValue base, PrStringView name, PrJsValue* out);
void jsDefineNamed(JsRealm* realm, JsObject* object, PrStringView name, PrJsValue value, JsPropertyFlags flags);

// ---------------------------------------------------------------------------------------------------------------------
// Functions

// OrdinaryFunctionCreate (ecma262/#sec-ordinaryfunctioncreate): creates a function of `code` that closes over
// `environment`.
JsFunctionObject* jsFunctionCreate(JsRealm* realm, JsCode* code, JsEnvironment* PR_NULLABLE environment);

// Makes the accessors of a sloppy function's own caller and arguments, the legacy reflection of its activations that
// the web relies on, which the restrictions on it (ecma262/#sec-forbidden-extensions) allow: of the function's
// innermost activation, the function that called it, unless that is strict or of another kind than a plain function,
// and a copy of its arguments, or null while it does not run. A strict function, an arrow, a method, a class, a
// generator or an async function has neither, and reads Function.prototype's %ThrowTypeError%.
void jsFunctionLegacyInit(JsRealm* realm);

// CreateBuiltinFunction (ecma262/#sec-createbuiltinfunction): creates a native function named `name` that takes
// `length` arguments. A host function's `fn` is null, and its caller sets its hostFn.
JsNativeObject* jsNativeCreate(JsRealm* realm, PrStringView name, uint32_t length, JsNativeFn PR_NULLABLE fn,
    uint32_t magic = 0);

// IsConstructor (ecma262/#sec-isconstructor). Returns true if `value` can be called with new.
bool jsIsConstructor(PrJsValue value);

// SpeciesConstructor (ecma262/#sec-speciesconstructor): the constructor whose instance a builtin makes in place of one
// of `object`'s kind, its constructor's Symbol.species (ecma262/#sec-symbol.species), or `fallback` where the
// constructor is undefined or its species is undefined or null.
bool jsSpeciesConstructor(JsRealm* realm, PrJsValue object, PrJsValue fallback, PrJsValue* out);

// Call (ecma262/#sec-call) and Construct (ecma262/#sec-construct). Calls a function with a receiver and arguments, or
// constructs with it as new does.
bool jsCall(JsRealm* realm, PrJsValue callee, PrJsValue receiver, const PrJsValue* PR_NULLABLE args, uint32_t argc,
    PrJsValue* out);
bool jsConstruct(JsRealm* realm, PrJsValue callee, const PrJsValue* PR_NULLABLE args, uint32_t argc,
    PrJsValue newTarget, PrJsValue* out);

// CreateDataPropertyOrThrow (ecma262/#sec-createdatapropertyorthrow): defines a data property that is writable,
// enumerable and configurable, or throws if the object holds one that cannot be redefined, or cannot take a new one.
bool jsCreateDataProperty(JsRealm* realm, JsObject* object, JsKey key, PrJsValue value);

// GetFunctionRealm (ecma262/#sec-getfunctionrealm): the realm of a function, of a bound function's target, or of a
// proxy's target, and the current realm for any other object. A revoked proxy throws.
bool jsFunctionRealm(JsRealm* realm, JsObject* function, JsRealm* PR_NONNULL* PR_NONNULL out);

// The prototype property of a constructor, or null if it is not an object.
bool jsConstructorPrototype(JsRealm* realm, JsObject* constructor, JsObject* PR_NULLABLE* PR_NONNULL out);

// GetPrototypeFromConstructor (ecma262/#sec-getprototypefromconstructor): the prototype of `newTarget`, or where it has
// none that is an object, the intrinsic of the realm of `newTarget` that `intrinsic` returns for a realm, as a builtin
// constructor makes its object with. A `newTarget` that is undefined takes the current realm's intrinsic.
template <typename Intrinsic>
bool jsPrototypeFromConstructor(JsRealm* realm, PrJsValue newTarget, Intrinsic intrinsic,
        JsObject* PR_NULLABLE* PR_NONNULL out) {
    JsObject* constructor = jsObjectOf(newTarget);
    *out = nullptr;
    if (constructor != nullptr && !jsConstructorPrototype(realm, constructor, out))
        return false;
    if (*out != nullptr)
        return true;
    JsRealm* functionRealm = realm;
    if (constructor != nullptr && !jsFunctionRealm(realm, constructor, &functionRealm))
        return false;
    *out = intrinsic(functionRealm);
    return true;
}

// InitializeInstanceElements (ecma262/#sec-initializeinstanceelements): defines the fields of a class constructor's
// instances on `object`, in order.
bool jsInitializeFields(JsRealm* realm, JsObject* object, JsFunctionObject* constructor);

// PrivateGet (ecma262/#sec-privateget), PrivateSet (ecma262/#sec-privateset) and PrivateElementFind's
// (ecma262/#sec-privateelementfind) question: a private element of an object, by its private name's key.
bool jsPrivateGet(JsRealm* realm, PrJsValue object, JsKey key, PrJsValue* out);
bool jsPrivateSet(JsRealm* realm, PrJsValue object, JsKey key, PrJsValue value);

// ScriptEvaluation (ecma262/#sec-runtime-semantics-scriptevaluation): runs a script's top-level code, and writes its
// completion value.
bool jsRunScript(JsRealm* realm, JsCode* code, PrJsValue* out);

// Runs an eval's code in `environment`, the environment of its caller's code at the call, or none for an indirect
// eval's, with `receiver` as the this of its top level, and writes its completion value.
bool jsRunEval(JsRealm* realm, JsCode* code, JsEnvironment* PR_NULLABLE environment, PrJsValue receiver, PrJsValue* out);

// The code of the script that runs innermost, which a native call made from, or null while none runs.
JsCode* PR_NULLABLE jsRunningCode(JsHeap* heap);

// The states of a generator, in its `magic`. An async generator's state is Executing while it awaits, and Draining
// while it completes the requests that it has queued after its end (ecma262/#sec-asyncgeneratordrainqueue).
enum {
    JsGeneratorState_SuspendedStart,
    JsGeneratorState_SuspendedYield,
    JsGeneratorState_Executing,
    JsGeneratorState_Completed,
    JsGeneratorState_Draining,
};
typedef uint8_t JsGeneratorState;

// GeneratorResume (ecma262/#sec-generatorresume) and GeneratorResumeAbrupt (ecma262/#sec-generatorresumeabrupt): runs a
// generator to its next yield or its end, and writes the iterator result that next, throw and return give. `mode` is a
// JsResume.
bool jsGeneratorResume(JsRealm* realm, JsInternalObject* generator, PrJsValue value, uint8_t mode, PrJsValue* out);

// Runs the suspended frame of a generator, an async generator or an async function's call with what it receives, until
// it suspends again or ends. Writes its result, what it yielded or returned, whether it suspended, and whether it
// suspended at an await. `mode` is a JsResume. Returns false with the exception that the frame threw pending.
bool jsFrameResume(JsRealm* realm, JsInternalObject* generator, PrJsValue value, uint8_t mode, PrJsValue* out,
    bool* suspended, bool* awaiting);

// InstanceofOperator (ecma262/#sec-instanceofoperator): the constructor's Symbol.hasInstance
// (ecma262/#sec-symbol.hasinstance), or whether `value` inherits from its prototype.
bool jsInstanceOf(JsRealm* realm, PrJsValue value, PrJsValue constructor, bool* out);

// OrdinaryHasInstance (ecma262/#sec-ordinaryhasinstance): whether `value` inherits from `constructor.prototype`.
bool jsOrdinaryHasInstance(JsRealm* realm, PrJsValue constructor, PrJsValue value, bool* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
