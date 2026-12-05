// Modules: their records, which a realm keeps by number, how they link and evaluate, their namespace objects, and the
// steps of import() and import.meta.
//
// ecma262 - https://tc39.es/ecma262/#sec-modules

#pragma once

#include "pr/js_module.h"

#include "js/src/js_compiler.h"
#include "js/src/js_heap.h"
#include "js/src/js_interp.h"
#include "js/src/js_object.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The module that a realm keeps by its number (prJsModuleParse), or null.
JsObject* PR_NULLABLE jsModuleOf(JsRealm* realm, uint32_t number);

// A module's number in its realm.
uint32_t jsModuleNumber(const JsObject* module);

// Makes `module` the module of the code and of each function's code in it, whose imports read through it.
void jsModuleAdopt(JsCode* code, JsObject* module);

// The value of a module's import entry `index` (JsModuleImportEntry), which the module's code reads (JsOp_GetImport):
// the binding of the module that it resolved to, which throws a ReferenceError in its temporal dead zone, or a module's
// namespace.
bool jsModuleGetImport(JsRealm* realm, JsObject* module, uint32_t index, PrJsValue* out);

// A module's import.meta (ecma262/#sec-meta-properties-runtime-semantics-evaluation), the same object at each read,
// which the host gives its properties as it is made.
JsObject* jsModuleImportMeta(JsRealm* realm, JsObject* module);

// import() (ecma262/#sec-import-calls) of the code of `module`, or of a script named `name`: the promise of the
// namespace of the module that `specifier` names, which the host loads.
JsInternalObject* jsModuleImport(JsRealm* realm, JsObject* PR_NULLABLE module, JsString* PR_NULLABLE name,
    PrJsValue specifier, PrJsValue options);

// Resumes the state of a module's body, which awaits, with what its await settled with: AsyncModuleExecutionFulfilled
// (ecma262/#sec-async-module-execution-fulfilled) and AsyncModuleExecutionRejected once the body ends. Returns false
// only if the heap terminates.
bool jsModuleResume(JsRealm* realm, JsInternalObject* state, PrJsValue value, uint8_t mode);

// Marks what a module's record reaches, and frees it.
void jsModuleMark(JsHeap* heap, JsInternalObject* module);
void jsModuleFinalize(JsInternalObject* module);

// A module namespace exotic object (ecma262/#sec-module-namespace-exotic-objects): a proxy whose handler is its module,
// whose internal methods these are.
bool jsIsModuleNamespace(const JsObject* object);
bool jsModuleNamespaceGetOwnProperty(JsRealm* realm, JsObject* ns, JsKey key, JsDescriptor* out);
bool jsModuleNamespaceDefineOwnProperty(JsRealm* realm, JsObject* ns, JsKey key, const JsDescriptor& descriptor, bool* done);
bool jsModuleNamespaceHas(JsRealm* realm, JsObject* ns, JsKey key, bool* out);
bool jsModuleNamespaceGet(JsRealm* realm, JsObject* ns, JsKey key, PrJsValue* out);
bool jsModuleNamespaceDelete(JsRealm* realm, JsObject* ns, JsKey key, bool* done);
bool jsModuleNamespaceOwnKeys(JsRealm* realm, JsObject* ns, RawArray<JsKey>* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
