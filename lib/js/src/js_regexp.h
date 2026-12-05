// RegExp: its objects over lib/regex's ECMAScript patterns, its builtins, and the methods of String that take one.
//
// ecma262 - https://tc39.es/ecma262/#sec-regexp-regular-expression-objects

#pragma once

#include "pr/regex.h"

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The flags of a RegExp, by the letters of its flags.
enum {
    JsRegExpFlag_HasIndices = 1 << 0,   // d
    JsRegExpFlag_Global = 1 << 1,       // g
    JsRegExpFlag_IgnoreCase = 1 << 2,   // i
    JsRegExpFlag_Multiline = 1 << 3,    // m
    JsRegExpFlag_DotAll = 1 << 4,       // s
    JsRegExpFlag_Unicode = 1 << 5,      // u
    JsRegExpFlag_UnicodeSets = 1 << 6,  // v
    JsRegExpFlag_Sticky = 1 << 7,       // y
};
typedef uint8_t JsRegExpFlags;

// Interns the names that RegExp's methods read (JsHeap::nameLastIndex and those after it).
void jsRegExpHeapInit(JsHeap* heap);

// Reads the letters of a RegExp's flags, as RegExpInitialize (ecma262/#sec-regexpinitialize) does. Returns false if one
// is not a flag, repeats, or is u beside v.
bool jsRegExpParseFlags(PrStringView letters, JsRegExpFlags* out);

// Compiles a pattern, which is WTF-8, with flags. Returns Syntax if the pattern is not one, and NotSupported for what
// lib/regex does not read: the v flag.
PrStatus jsRegExpCompile(PrStringView pattern, JsRegExpFlags flags, PrRegex* PR_NULLABLE* PR_NONNULL out);

// IsRegExp (ecma262/#sec-isregexp): whether a value is an object whose Symbol.match (ecma262/#sec-symbol.match) says it
// is one, or a RegExp.
bool jsIsRegExp(JsRealm* realm, PrJsValue value, bool* out);

// RegExpCreate (ecma262/#sec-regexpcreate). Creates a RegExp of `pattern` and `flags`, or throws a SyntaxError if the
// pattern is not one.
bool jsRegExpCreate(JsRealm* realm, JsString* pattern, JsRegExpFlags flags, JsInternalObject* PR_NULLABLE* PR_NONNULL out);

// Makes a RegExp of `pattern` and `flags` whose regex, compiled from them, it takes the caller's reference to, as a
// literal's evaluation does.
JsInternalObject* jsRegExpMake(JsRealm* realm, JsString* pattern, JsRegExpFlags flags, PrRegex* regex);

// Defines RegExp and its prototype, and the methods of String.prototype (ecma262/#sec-string.prototype) that take a
// RegExp.
void jsRegExpInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
