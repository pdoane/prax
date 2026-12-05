// A window's module scripts in lib/js (html/#module-script): the window's module map (html/#module-map), which the page
// fetches and the engine parses into the realm's modules, and the host's side of the realm's import() and import.meta.
//
// html - https://html.spec.whatwg.org/multipage/

#pragma once

#include "pr/html.h"
#include "pr/js.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

#include "html/js/src/html_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A module of a window's module map, or an inline module script's, by the host's number for it: its name, which is its
// URL, or a name of its own for an inline script, its base URL, which its imports resolve against, its type, its module
// in the realm once it parses, and the modules that it imports. A module that fails to parse, or that names a specifier
// that does not resolve, keeps its error in the window's table of errors (kHtmlJsWindowModuleErrors).
struct HtmlJsModule {
    PrRawString name;
    PrRawString base;
    PrHtmlModuleType type;
    uint32_t module;                // the realm's number for it, or kPrJsNoModule
    uint32_t error;                 // its index in the window's table of errors, or kJsNone for none
    bool parsed;
    RawArray<uint32_t> requests;    // the host's numbers of the modules that it imports
};

// The module scripts of a window's realm, and the base URLs of its classic scripts, which an import() of their code
// resolves against.
struct HtmlJsModules {
    RawArray<HtmlJsModule> modules;
    RawArray<PrRawString> classicNames;
    RawArray<PrRawString> classicBases;
    uint32_t inlineModules;
    uint32_t errors;                // the errors in the window's table
    uint32_t evaluating;            // the module scripts whose evaluations have not settled
};

// Makes the window's realm the host of its modules.
void htmlJsDefineModules(HtmlJsRealm* realm);

// Frees what the realm keeps of its modules.
void htmlJsModulesReset(HtmlJsRealm* realm);

// The page's parseModule (PrHtmlHost::parseModule) in the window's realm.
uint32_t htmlJsParseModule(HtmlJsRealm* realm, const PrHtmlScript* script, PrHtmlModuleRequestFn request,
    void* PR_NULLABLE requestContext);

// Runs a module script (html/#run-a-module-script): reports the first parse error of its graph, or links and evaluates
// it, and reports what its evaluation rejects with.
void htmlJsRunModule(HtmlJsRealm* realm, uint32_t module);

// The number of the window's module scripts whose evaluations have not settled, which its load waits for.
uint32_t htmlJsModulesEvaluating(const HtmlJsRealm* realm);

// Records the base URL of the classic script named `name`, which an import() of its code resolves against.
void htmlJsRecordClassicScript(HtmlJsRealm* realm, PrStringView name, PrStringView base);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
