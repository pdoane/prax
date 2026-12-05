// Modules (ecma262/#sec-modules) of a realm. A host parses each module that a graph names, by its number in the realm,
// and resolves the specifiers that a module imports to those numbers as the realm links it. A realm keeps its modules
// as long as it lives, as a window's module map does (html/#module-map).
//
// ecma262 - https://tc39.es/ecma262/

#pragma once

#include "pr/base.h"
#include "pr/js.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// No module: a script's code, or a failure.
PR_CONSTANT uint32_t kPrJsNoModule = 0xFFFFFFFFu;

// What a realm's modules ask of the host. Each function is called with `context`. A referrer is the module whose code
// asks, or kPrJsNoModule for a script's, which its name names (prJsEvaluate).
typedef struct PrJsModuleHost {
    void* PR_NULLABLE context;

    // Resolves the module that `referrer` imports as `specifier`, with the type that its import attributes give, or the
    // null view if they give none, which an empty type is not: returns the number of a module of the realm, or
    // kPrJsNoModule after throwing. Linking asks once for each module that a module imports.
    uint32_t (*resolve)(void* PR_NULLABLE context, PrJsRealm* realm, uint32_t referrer, PrStringView specifier,
        PrStringView type);

    // Loads the module that an import() of `referrer`, named `referrerName`, asks for
    // (ecma262/#sec-HostLoadImportedModule), and later calls prJsImportFinish with `request`, whether it loads or
    // fails. Null rejects every import().
    void (*PR_NULLABLE import)(void* PR_NULLABLE context, PrJsRealm* realm, uint32_t referrer,
        PrStringView referrerName, PrStringView specifier, PrStringView type, uint32_t request);

    // Gives the module's import.meta its properties (ecma262/#sec-hostgetimportmetaproperties), as script first reads
    // it. Null leaves it empty.
    void (*PR_NULLABLE meta)(void* PR_NULLABLE context, PrJsRealm* realm, uint32_t module, PrJsObject* meta);
} PrJsModuleHost;

// Sets the host of the realm's modules. Without one, a module that imports anything fails to link.
void prJsRealmSetModuleHost(PrJsRealm* realm, const PrJsModuleHost* host);

// Parses a source text module (ecma262/#sec-parsemodule) named `name`, its URL, whose first line is `firstLine`, as an
// inline script's is its line in its document. Returns its number, or kPrJsNoModule with the SyntaxError pending.
uint32_t prJsModuleParse(PrJsRealm* realm, PrStringView source, PrStringView name, uint32_t firstLine);

// Creates a module whose one export, default, is `value`, as a JSON module's is (html/#creating-a-json-module-script).
// Returns its number.
uint32_t prJsModuleCreateDefault(PrJsRealm* realm, PrStringView name, PrJsValue value);

// The modules that a module imports (ecma262/#sec-modulerequest-record): their count, and each one's specifier and the
// type that its import attributes give, or the null view if they give none. The views live as long as the realm.
uint32_t prJsModuleRequestCount(PrJsRealm* realm, uint32_t module);
PrStringView prJsModuleRequestSpecifier(PrJsRealm* realm, uint32_t module, uint32_t index);
PrStringView prJsModuleRequestType(PrJsRealm* realm, uint32_t module, uint32_t index);

// Link (ecma262/#sec-moduledeclarationlinking): resolves the module's graph, and makes the environments of its modules.
// Returns false with the error pending, which leaves the graph to link again.
bool prJsModuleLink(PrJsRealm* realm, uint32_t module);

// Evaluate (ecma262/#sec-moduleevaluation) of a linked module: returns the promise that settles once the module and its
// graph have evaluated, in the current scope. A module that has evaluated returns the same promise. Returns null as
// script terminates (prJsExceptionTerminates), with the termination pending, as the promise would then never settle.
PrJsObject* PR_NULLABLE prJsModuleEvaluate(PrJsRealm* realm, uint32_t module);

// Finishes import()'s `request` (PrJsModuleHost::import), which is pending: with the module that it loaded, which this
// links and evaluates, or with kPrJsNoModule and the error that rejects it. Each request is finished once, after which
// its number may name a new one. Settling the promise runs no script; evaluating the module runs the module's, in the
// realm, before this returns, and its exceptions reject the promise. Returns false as script terminates, with the
// termination pending, which leaves the promise to wait.
bool prJsImportFinish(PrJsRealm* realm, uint32_t request, uint32_t module, PrJsValue error);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
