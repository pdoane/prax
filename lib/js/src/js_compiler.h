// The compiler: a parsed script, resolved into scopes and compiled into register code that the interpreter runs.

#pragma once

#include "js/src/js_heap.h"
#include "js/src/js_parser.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The registers of a frame that every function has: its receiver, itself, and the new.target of a construction, which a
// call sees as undefined. The parameters follow.
constexpr uint32_t kJsRegisterThis = 0;
constexpr uint32_t kJsRegisterCallee = 1;
constexpr uint32_t kJsRegisterNewTarget = 2;
constexpr uint32_t kJsRegisterFirstParameter = 3;

// The bit of DefinePrivateMethod's kind for the second half of a static private accessor, which joins the element of
// the first that its class defined, as ClassDefinitionEvaluation
// (ecma262/#sec-runtime-semantics-classdefinitionevaluation) makes the pair one element.
constexpr uint32_t kJsPrivatePairHalf = 0x100;

// The instructions, each followed by its operands: registers (r), constants (k), names (n), counts and targets. How
// SetGlobal writes: as a sloppy or a strict assignment, as the initialization of a script's let or const, as a script's
// or an eval's function, which CreateGlobalFunctionBinding (ecma262/#sec-createglobalfunctionbinding) defines, or as a
// block's function that its var takes, unless the realm declares the name lexically
// (ecma262/#sec-block-level-function-declarations-web-legacy-compatibility-semantics).
enum {
    JsGlobalSet_Sloppy,
    JsGlobalSet_Strict,
    JsGlobalSet_Initialize,
    JsGlobalSet_Function,
    JsGlobalSet_EvalFunction,
    JsGlobalSet_BlockFunction,
};
typedef uint8_t JsGlobalSet;

// What DeclareGlobal declares: a var, made an undefined property of the global object if it is missing, a function,
// which a property of the global object must allow (ecma262/#sec-candeclareglobalfunction) before its SetGlobal defines
// it, or a let or a const, made an uninitialized binding of the realm's declarative record. An eval's vars and
// functions are properties that a delete removes (ecma262/#sec-evaldeclarationinstantiation). The var of a block's
// function, in a script or an eval, is made as a var is where the realm declares no let or const of the name, and the
// global object allows it, and is left out without an error elsewhere
// (ecma262/#sec-block-level-function-declarations-web-legacy-compatibility-semantics).
enum {
    JsGlobalDeclaration_Var,
    JsGlobalDeclaration_Function,
    JsGlobalDeclaration_EvalVar,
    JsGlobalDeclaration_EvalFunction,
    JsGlobalDeclaration_Let,
    JsGlobalDeclaration_Const,
    JsGlobalDeclaration_BlockFunction,
    JsGlobalDeclaration_EvalBlockFunction,
};
typedef uint8_t JsGlobalDeclaration;

// The instructions, each a word followed by its operands' words: r a register, n a name, k a constant, and a target an
// instruction's offset.
enum {
    JsOp_Load,                  // r dst, k constant
    JsOp_LoadUndefined,         // r dst
    JsOp_LoadNull,              // r dst
    JsOp_LoadTrue,              // r dst
    JsOp_LoadFalse,             // r dst
    JsOp_LoadHole,              // r dst
    JsOp_GlobalThis,            // r dst: the realm's global this value, a script's this
    JsOp_Move,                  // r dst, r src
    JsOp_CheckHole,             // r value, n name: a ReferenceError before the binding's declaration
    JsOp_GetEnv,                // r dst, depth, index
    JsOp_SetEnv,                // depth, index, r src
    JsOp_PushEnv,               // size
    JsOp_PopEnv,
    JsOp_CopyEnv,               // a new copy of the current environment, for a loop's next iteration
    JsOp_SaveEnv,               // r dst: the current environment, which RestoreEnv returns to
    JsOp_RestoreEnv,            // r src
    JsOp_GetGlobal,             // r dst, n name, cache: a ReferenceError if it is missing
    JsOp_TypeofGlobal,          // r dst, n name, cache: the typeof of a global, undefined if it is missing
    JsOp_SetGlobal,             // n name, r src, JsGlobalSet mode
    JsOp_DeclareGlobal,         // n name, JsGlobalDeclaration kind, define: checks a declaration of the script, and
                                // makes it if define is 1, once every declaration is checked
    JsOp_DeleteGlobal,          // r dst, n name
    JsOp_HasGlobal,             // r dst, n name: HasBinding (ecma262/#sec-global-environment-records-hasbinding-n) of
                                // the realm's global environment, which a strict assignment resolves its name by
    JsOp_HasProperty,           // r dst, r object, n name: whether a with's object has the name
    JsOp_GetProp,               // r dst, r object, n name, cache
    JsOp_SetProp,               // r object, n name, r src, store cache
    JsOp_GetElem,               // r dst, r object, r key
    JsOp_SetElem,               // r object, r key, r src
    JsOp_DeleteProp,            // r dst, r object, n name
    JsOp_DeleteElem,            // r dst, r object, r key
    JsOp_In,                    // r dst, r key, r object
    JsOp_InstanceOf,            // r dst, r object, r constructor
    JsOp_Add,                   // r dst, r a, r b; the binary operators up to Ge take the same operands
    JsOp_Sub,
    JsOp_Mul,
    JsOp_Div,
    JsOp_Mod,
    JsOp_Exp,
    JsOp_Shl,
    JsOp_Shr,
    JsOp_Ushr,
    JsOp_BitAnd,
    JsOp_BitOr,
    JsOp_BitXor,
    JsOp_Eq,
    JsOp_Ne,
    JsOp_StrictEq,
    JsOp_StrictNe,
    JsOp_Lt,
    JsOp_Le,
    JsOp_Gt,
    JsOp_Ge,
    JsOp_Neg,                   // r dst, r src; the unary operators up to ToString (ecma262/#sec-tostring) take the
                                // same operands
    JsOp_ToNumeric,
    JsOp_ToNumber,
    JsOp_Not,
    JsOp_BitNot,
    JsOp_Typeof,
    JsOp_Inc,
    JsOp_Dec,
    JsOp_ToString,
    JsOp_Jump,                  // target
    JsOp_JumpIfTrue,            // r condition, target
    JsOp_JumpIfFalse,           // r condition, target
    JsOp_JumpIfNullish,         // r value, target
    JsOp_JumpUnlessStrictEq,    // r a, r b, target: a condition's comparison and its jump, which jumps if it is false
    JsOp_JumpUnlessStrictNe,    // r a, r b, target
    JsOp_JumpUnlessLt,          // r a, r b, target
    JsOp_JumpUnlessLe,          // r a, r b, target
    JsOp_JumpUnlessGt,          // r a, r b, target
    JsOp_JumpUnlessGe,          // r a, r b, target
    JsOp_JumpIfStrictEq,        // r a, r b, target: a condition's comparison and its jump, which jumps if it is true
    JsOp_JumpIfStrictNe,        // r a, r b, target
    JsOp_JumpIfLt,              // r a, r b, target
    JsOp_JumpIfLe,              // r a, r b, target
    JsOp_JumpIfGt,              // r a, r b, target
    JsOp_JumpIfGe,              // r a, r b, target
    JsOp_NewObject,             // r dst, the properties that its literal defines, which it makes room for
    JsOp_NewArray,              // r dst
    JsOp_NewRegExp,             // r dst, k pattern, JsRegExpFlags flags
    JsOp_NewClass,              // r dst, function, r heritage or kJsNone: the constructor into dst, its prototype into
                                // the register after
    JsOp_DefineMethod,          // r object, r key, r function, JsPropertyKind: a method or an accessor with its home
    JsOp_AddField,              // r constructor, r key, r initializer or undefined: a field of its instances
    JsOp_AddPrivateMethod,      // r constructor, r key, r function, JsPropertyKind: a private method or accessor of its
                                // instances, which they get before their fields
    JsOp_DefinePrivateMethod,   // r object, r key, r function, JsPropertyKind: a static private method or accessor,
                                // with kJsPrivatePairHalf for an accessor's half whose other half the class defined
    JsOp_DefineOwnField,        // r object, r key, r value: CreateDataPropertyOrThrow
                                // (ecma262/#sec-createdatapropertyorthrow), or a private name's PrivateFieldAdd
                                // (ecma262/#sec-privatefieldadd)
    JsOp_NewPrivateName,        // r dst, k description: a private name of a class's evaluation
    JsOp_GetPrivate,            // r dst, r object, r key
    JsOp_SetPrivate,            // r object, r key, r src
    JsOp_HasPrivate,            // r dst, r object, r key: `#name in object`
    JsOp_SetHome,               // r function, r home object
    JsOp_SetFunctionName,       // r function, r key, JsPropertyKind: SetFunctionName (ecma262/#sec-setfunctionname) of
                                // a function or class as it is made, by a key that only its evaluation knows, with a
                                // getter's or a setter's prefix
    JsOp_ToKey,                 // r dst, r value: the property key of a value, as a string or a number
    JsOp_SuperCall,             // r dst, r function, r newTarget, r first, count: constructs with the parent class
    JsOp_InitThis,              // r this: throws if a derived constructor's this is bound already
    JsOp_InitFields,            // r object, r function: defines the fields of the function's class on the object
    JsOp_SuperBase,             // r dst, r function: GetSuperBase (ecma262/#sec-getsuperbase), the prototype of the
                                // function's home object, or null
    JsOp_SuperGet,              // r dst, r base, r key, r receiver: GetValue (ecma262/#sec-getvalue) of a super
                                // reference to the base's property, whose key converts only after a null base throws
    JsOp_SuperSet,              // r base, r key, r value, r receiver: PutValue (ecma262/#sec-putvalue) of one, which
                                // throws on failure in strict code
    JsOp_ThrowSuperDelete,
    JsOp_DerivedReturn,          // r value, r this: a derived constructor's return
    JsOp_ArrayPush,              // r array, r src
    JsOp_ArrayHole,              // r array
    JsOp_ArraySpread,            // r array, r iterable: pushes each of the iterable's values
    JsOp_CopyDataProperties,     // r object, r src, r excluded or kJsNone: the source's own enumerable properties, but
                                 // the keys in the excluded array
    JsOp_RequireObjectCoercible, // r value: throws if it is undefined or null
    JsOp_DefineField,            // r object, r key, r src
    JsOp_DefineNamedField,       // r object, n name, r src, store cache: a literal's property of an identifier's name
    JsOp_SetLiteralProto,        // r object, r src: a literal's __proto__, its prototype if src is an object or null
    JsOp_DefineGetter,           // r object, r key, r function
    JsOp_DefineSetter,           // r object, r key, r function
    JsOp_Closure,                // r dst, function index
    JsOp_Call,                   // r dst, r callee, r receiver or kJsNone for undefined, r first argument, count
    JsOp_New,                    // r dst, r callee, r first argument, count
    JsOp_CallEval,               // r dst, r callee, r receiver or kJsNone, r first argument, count, site: a call, or a
                                 // direct eval (JsEvalSite) of the code if the callee is %eval%
    JsOp_Return,                 // r src
    JsOp_Throw,                  // r src
    JsOp_ThrowConst,             // n name: an assignment to a constant
    JsOp_ForInStart,             // r iterator, r object
    JsOp_ForInNext,              // r dst, r iterator, target when done
    JsOp_GetIterator,            // r iterator, r object, async: the iterator into the register, and its next into the
                                 // one after, an async iterator (ecma262/#sec-getiterator) if async is 1
    JsOp_IteratorStep,           // r dst, r iterator, target when done
    JsOp_IteratorClose,          // r iterator: the iterator's return, whose errors throw
    JsOp_DisposeCapability,      // r dst: a new DisposeCapability, a scope's resources (js_dispose.h)
    JsOp_AddDisposable,          // r capability, r value, hint: adds a using declaration's value (JsDisposeHint)
    JsOp_Dispose,                // r capability, r error, thrown: disposes of the resources, all sync, with a
                                 // completion that threw the error if thrown is 1, and throws what that leaves
    JsOp_DisposeBegin,           // r capability, r error, thrown: begins an async disposal, as Dispose
    JsOp_DisposeStep,            // r awaits, r capability, r awaited: disposes until a resource awaits, and writes
                                 // whether one does and what it awaits
    JsOp_DisposeAwaited,         // r capability, r value, rejected: what the await settled with
    JsOp_DisposeEnd,             // r capability: ends an async disposal, and throws what its completion threw
    JsOp_InitialYield,           // a generator function's call: makes the generator, which resumes after its parameters
    JsOp_Yield,                  // r received, r value, raw: suspends, with value as next's result, or its iterator
                                 // result made unless raw; resumes with what next, throw or return gives in received,
                                 // and the JsResume in the register after
    JsOp_AsyncStart,             // an async function's call: makes the state of the call, whose promise the call
                                 // returns
    JsOp_Await,                  // r received, r value, 0: suspends until the value's promise settles, and resumes as a
                                 // yield does, with what it settles with and a JsResume of next or throw
    JsOp_DelegateStep,           // r result, r iterator, r received, target: yield*'s call of its iterator's next,
                                 // throw or return, by the JsResume after received; a return that the iterator does not
                                 // define jumps to target
    JsOp_IteratorCloseQuiet,     // r iterator: the iterator's return, whose errors yield to the pending exception
    JsOp_RequireObject,          // r value: throws a TypeError unless it is an object, as an iterator's result is
    JsOp_ThrowError,             // k message, kind: an error of the PrJsErrorKind
    JsOp_GetImport,              // r dst, entry: the binding that the module's import entry names
                                 // (JsModuleImportEntry), which throws in its temporal dead zone
    JsOp_ImportMeta,             // r dst: the module's import.meta
    JsOp_ImportCall,             // r dst, r specifier, r options or kJsNone: import()'s promise
    JsOp_Arguments,              // r dst
    JsOp_Rest,                   // r dst, first argument
    JsOp_Safepoint,              // a loop's back edge, where the collector may run
    JsOp_Count,
};
typedef uint8_t JsOp;

// The operand of an op that is a jump's target: its index among the instruction's fields, or kJsNone for an op without
// one. The compiler writes it as a distance from the jump.
uint32_t jsJumpField(JsOp op);

// How a generator resumes: with next's value, throw's exception, or return's value, at the yield that suspended it.
enum {
    JsResume_Next,
    JsResume_Throw,
    JsResume_Return,
};
typedef uint8_t JsResume;

// The count of a call's arguments that a spread makes: the register of the first holds an array of them.
constexpr uint32_t kJsSpreadArguments = kJsNone;

// What a module imports and exports (ecma262/#sec-source-text-module-records), as its code refers to it: each import's
// entry is the operand of the code's GetImport. Names are the heap's.
struct JsModuleImportEntry {
    uint32_t request;
    uint32_t name;              // the name that the request exports, or kJsNone for its namespace
    uint32_t local;             // the binding's own name
};

// An export: a local one of a slot of the module's environment, an indirect one of a request's export, or for a star
// export, every name of a request but default.
struct JsModuleExportEntry {
    uint32_t name;              // the name that the module exports, or kJsNone for a star export
    uint32_t slot;              // a local export's slot, or kJsNone
    uint32_t request;           // an indirect or a star export's request, or kJsNone
    uint32_t importName;        // the name that an indirect export's request exports, or kJsNone for its namespace
};

// A module's entries, as the compiler found them (ecma262/#sec-parsemodule).
struct JsModuleInfo {
    RawArray<JsModuleImportEntry> imports;
    RawArray<JsModuleExportEntry> localExports;
    RawArray<JsModuleExportEntry> indirectExports;
    RawArray<JsModuleExportEntry> starExports;
};

// Frees what a JsModuleInfo holds.
void jsModuleInfoReset(JsModuleInfo* info);

// Compiles a parsed module (jsParseModule) into the code of its body, a generator's (JsCodeFlag_Module), and writes
// what it imports and exports to `info`. A call of the code's function makes the module's environment, with its
// functions, and suspends before the body, which resuming the state that the call returns evaluates.
JsCode* PR_NULLABLE jsCompileModule(JsRealm* realm, const JsTree* tree, JsString* PR_NULLABLE source, JsModuleInfo* info,
    JsSourceError* error);

// Compiles a parsed script of `realm` into the code of its top level, in the current scope. The code keeps the objects
// of its literals that are one object at each evaluation, such as a tagged template's strings, which are the realm's.
// Returns null with `error` if the script is not one that the compiler reads.
JsCode* PR_NULLABLE jsCompile(JsRealm* realm, const JsTree* tree, JsString* PR_NULLABLE source, JsSourceError* error);

// Compiles a parsed eval's code (jsParse, jsParseEval) of `realm` as jsCompile compiles a script: an indirect eval's
// without a caller, or the code of `caller`'s direct eval `site` (JsEvalSite), which reaches the scopes around the
// call. Its top level runs in the caller's environment at the call (jsRunEval).
JsCode* PR_NULLABLE jsCompileEval(JsRealm* realm, const JsTree* tree, JsString* PR_NULLABLE source,
    const JsCode* PR_NULLABLE caller, uint32_t site, JsSourceError* error);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
