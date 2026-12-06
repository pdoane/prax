// RegExp: objects that hold a compiled pattern, the builtins that run it, and the methods of String that search with a
// pattern. A String method calls its argument's Symbol.match (ecma262/#sec-symbol.match), Symbol.replace
// (ecma262/#sec-symbol.replace), Symbol.search (ecma262/#sec-symbol.search) or Symbol.split
// (ecma262/#sec-symbol.split), which RegExp.prototype (ecma262/#sec-regexp.prototype) defines, and otherwise searches
// for a string.
//
// ecma262 - https://tc39.es/ecma262/#sec-regexp-regular-expression-objects

#include "js/src/js_regexp.h"

#include "pr/ascii.h"
#include "pr/raw_array.h"
#include "pr/string_ops.h"
#include "pr/utf8.h"

#include "js/src/js_builtins.h"
#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// The letters of the flags, in the order that the flags getter writes them.
constexpr char kFlagLetters[] = "dgimsuvy";
constexpr JsRegExpFlags kFlagBits[] = {
    JsRegExpFlag_HasIndices, JsRegExpFlag_Global, JsRegExpFlag_IgnoreCase, JsRegExpFlag_Multiline,
    JsRegExpFlag_DotAll, JsRegExpFlag_Unicode, JsRegExpFlag_UnicodeSets, JsRegExpFlag_Sticky,
};

// The names of the flags' getters, in the same order.
constexpr PrStringView kFlagNames[] = {
    "hasIndices", "global", "ignoreCase", "multiline", "dotAll", "unicode", "unicodeSets", "sticky",
};

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

JsString* text(JsHeap* heap, PrStringView value) {
    return jsStringFromText(heap, value);
}

// A RegExp's magic, above its flags: %RegExp% of its realm made it, as RegExpAlloc
// (tc39/proposal-regexp-legacy-features) notes in [[LegacyFeaturesEnabled]], so its matches update the realm's legacy
// static properties, and compile may change it.
constexpr uint32_t kRegExpLegacy = 1u << 8;

// UpdateLegacyRegExpStaticProperties and InvalidateLegacyRegExpStaticProperties (tc39/proposal-regexp-legacy-features)
// after a match in `realm`: a RegExp of the realm with its legacy features, `enabled`, gives the realm's properties its
// match, and any other leaves them empty, which their getters throw for.
void noteLegacyMatch(JsRealm* realm, bool enabled, const JsString* string, const RawArray<PrRegexGroup>& groups) {
    JsRegExpLegacy& legacy = realm->regExpLegacy;
    if (!enabled) {
        legacy.input = kJsHole;
        legacy.subject = kJsHole;
        return;
    }
    legacy.input = jsCellValue(string);
    legacy.subject = jsCellValue(string);
    for (uint32_t g = 0; g < 10; ++g)
        legacy.groups[g] = g < groups.count ? groups.data[g] : PrRegexGroup{kPrRegexGroupNone, kPrRegexGroupNone};
    legacy.lastParen = {kPrRegexGroupNone, kPrRegexGroupNone};
    if (groups.count > 1)
        legacy.lastParen = groups.data[groups.count - 1];
}

JsInternalObject* PR_NULLABLE regExpOf(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && object->objectClass == JsObjectClass_RegExp ? jsAs<JsInternalObject>(object) : nullptr;
}

JsKey lastIndexKey(JsHeap* heap) {
    return jsKeyName(heap->nameLastIndex);
}

bool lastIndexOf(JsRealm* realm, JsObject* regexp, uint64_t* out) {
    PrJsValue value = kJsUndefined;
    double number = 0;
    if (!jsGet(realm, jsCellValue(regexp), lastIndexKey(realm->heap), &value) || !jsToNumber(realm, value, &number))
        return false;
    number = jsToIntegerOrInfinity(number);
    *out = number <= 0 ? 0 : number >= 9007199254740991.0 ? 9007199254740991ull : uint64_t(number);
    return true;
}

bool setLastIndex(JsRealm* realm, JsObject* regexp, double value) {
    return jsSet(realm, jsCellValue(regexp), lastIndexKey(realm->heap), jsNumber(value), true);
}

// AdvanceStringIndex (ecma262/#sec-advancestringindex): the index after the element at `index`, a code point if
// `unicode`.
uint64_t advance(const JsString* string, uint64_t index, bool unicode) {
    if (!unicode || index + 1 >= string->length)
        return index + 1;
    uint32_t units = 1;
    jsStringCodePointAt(string, uint32_t(index), &units);
    return index + units;
}

bool interrupted(void* PR_NULLABLE context) {
    JsHeap* heap = static_cast<JsHeap*>(context);
    return heap->interruptFn != nullptr && heap->interruptFn(heap->interruptContext);
}

// A match of a RegExp's pattern: its groups by unit index, which hold the whole match first.
struct Match {
    RawArray<PrRegexGroup> groups;
};

// Runs the pattern over `string` from `start`, anchored there if `sticky`. Returns false if the heap stopped it, with
// the exception that stops script pending, and writes whether it matched.
bool search(JsRealm* realm, JsInternalObject* regexp, const JsString* string, uint64_t start, bool sticky, Match* match,
        bool* matched) {
    *matched = false;
    if (start > string->length)
        return true;
    // A pattern of code points starts at the code point that holds the unit at `start`: a start between the halves of a
    // surrogate pair is the pair's (ecma262/#sec-regexpbuiltinexec, the character of element lastIndex).
    bool unicode = (regexp->magic & (JsRegExpFlag_Unicode | JsRegExpFlag_UnicodeSets)) != 0;
    if (unicode && start > 0 && start < string->length && (jsStringUnitAt(string, uint32_t(start)) & 0xfc00) == 0xdc00 &&
            (jsStringUnitAt(string, uint32_t(start - 1)) & 0xfc00) == 0xd800)
        --start;
    const PrRegex* regex = regexp->regex;
    match->groups.resize(prRegexGroupCount(regex));
    PrRegexSearchOptions options = {
        .start = jsStringOffset(string, uint32_t(start)),
        .anchored = sticky,
        .interruptFn = interrupted,
        .context = realm->heap,
        .maxBacktrackBytes = realm->heap->maxRegexBacktrackBytes,
    };
    PrRegexOutcome outcome = prRegexSearchFrom(regex, jsStringView(string), &options, match->groups.data,
        match->groups.count);
    if (outcome == PrRegexOutcome_Interrupted)
        return jsTerminate(realm);
    // A search that would take more memory to go back than it may throws, as a call stack past its depth does.
    if (outcome == PrRegexOutcome_Exhausted)
        return jsThrow(realm, PrJsErrorKind_RangeError, "Maximum call stack size exceeded");
    *matched = outcome == PrRegexOutcome_Match;
    // The search reports byte offsets, and a match's groups are unit indices.
    for (uint32_t g = 0; *matched && !jsStringIsAscii(string) && g < match->groups.count; ++g) {
        PrRegexGroup& group = match->groups.data[g];
        if (group.start != kPrRegexGroupNone) {
            group.start = jsStringUnitIndex(string, group.start);
            group.end = jsStringUnitIndex(string, group.end);
        }
    }
    return true;
}

// RegExpBuiltinExec (ecma262/#sec-regexpbuiltinexec), to the match: reads and writes lastIndex as a global or sticky
// RegExp does.
bool execute(JsRealm* realm, JsInternalObject* regexp, const JsString* string, Match* match, bool* matched) {
    // lastIndex converts before the flags are read, as its valueOf may compile the RegExp anew.
    uint64_t lastIndex = 0;
    if (!lastIndexOf(realm, regexp, &lastIndex))
        return false;
    JsRegExpFlags flags = JsRegExpFlags(regexp->magic);
    bool global = (flags & JsRegExpFlag_Global) != 0;
    bool sticky = (flags & JsRegExpFlag_Sticky) != 0;
    if (!global && !sticky)
        lastIndex = 0;
    if (!search(realm, regexp, string, lastIndex, sticky, match, matched))
        return false;
    if (!*matched)
        return !(global || sticky) || setLastIndex(realm, regexp, 0);
    noteLegacyMatch(realm, regexp->realm == realm && (regexp->magic & kRegExpLegacy) != 0, string, match->groups);
    if (global || sticky)
        return setLastIndex(realm, regexp, match->groups.data[0].end);
    return true;
}

PrJsValue groupValue(JsHeap* heap, const JsString* string, PrRegexGroup group) {
    if (group.start == kPrRegexGroupNone)
        return kJsUndefined;
    return jsCellValue(jsStringSlice(heap, string, group.start, group.end));
}

// The groups object of a match's groups, one for each of the pattern's, with a property for each named group, or
// undefined if the pattern names none.
PrJsValue namedGroups(JsRealm* realm, JsInternalObject* regexp, const JsString* string, const PrRegexGroup* matched) {
    JsHeap* heap = realm->heap;
    JsObject* groups = nullptr;
    for (uint32_t g = 1; g < prRegexGroupCount(regexp->regex); ++g) {
        PrStringView name = prRegexGroupName(regexp->regex, g);
        if (name.data == nullptr)
            continue;
        if (groups == nullptr)
            groups = jsObjectCreate(heap, nullptr, JsObjectClass_Plain);
        // Alternatives may repeat a name, of which at most one group takes part: the property is made at the name's
        // first group, and holds what the group that took part matched.
        JsKey key = jsKeyOf(heap, text(heap, name));
        JsProperty existing = jsFindOwn(heap, groups, key);
        if (existing.value == nullptr)
            jsDefineOwn(heap, groups, key, groupValue(heap, string, matched[g]), JsPropertyFlag_Default);
        else if (matched[g].start != kPrRegexGroupNone)
            *existing.value = groupValue(heap, string, matched[g]);
    }
    return groups != nullptr ? jsCellValue(groups) : kJsUndefined;
}

// The array that exec returns for a match, as RegExpBuiltinExec (ecma262/#sec-regexpbuiltinexec) makes it: the groups'
// strings, index, input, groups, and indices with the d flag.
JsObject* matchArray(JsRealm* realm, JsInternalObject* regexp, JsString* string, const Match& match) {
    JsHeap* heap = realm->heap;
    JsArrayObject* array = jsArrayCreate(heap, realm, 0);
    for (uint32_t g = 0; g < match.groups.count; ++g)
        jsArrayPush(array, groupValue(heap, string, match.groups.data[g]));
    jsDefineNamed(realm, array, "index", jsNumber(match.groups.data[0].start), JsPropertyFlag_Default);
    jsDefineNamed(realm, array, "input", jsCellValue(string), JsPropertyFlag_Default);
    PrJsValue groups = namedGroups(realm, regexp, string, match.groups.data);
    jsDefineNamed(realm, array, "groups", groups, JsPropertyFlag_Default);
    if ((regexp->magic & JsRegExpFlag_HasIndices) != 0) {
        JsObject* indices = jsArrayCreate(heap, realm, 0);
        JsObject* named = jsObjectOf(groups) != nullptr ? jsObjectCreate(heap, nullptr, JsObjectClass_Plain) : nullptr;
        for (uint32_t g = 0; g < match.groups.count; ++g) {
            PrRegexGroup group = match.groups.data[g];
            PrJsValue pair = kJsUndefined;
            if (group.start != kPrRegexGroupNone) {
                JsObject* bounds = jsArrayCreate(heap, realm, 0);
                jsArrayPush(bounds, jsNumber(group.start));
                jsArrayPush(bounds, jsNumber(group.end));
                pair = jsCellValue(bounds);
            }
            jsArrayPush(indices, pair);
            PrStringView name = prRegexGroupName(regexp->regex, g);
            if (named != nullptr && name.data != nullptr) {
                JsKey key = jsKeyOf(heap, text(heap, name));
                JsProperty existing = jsFindOwn(heap, named, key);
                if (existing.value == nullptr)
                    jsDefineOwn(heap, named, key, pair, JsPropertyFlag_Default);
                else if (group.start != kPrRegexGroupNone)
                    *existing.value = pair;
            }
        }
        jsDefineNamed(realm, indices, "groups", named != nullptr ? jsCellValue(named) : kJsUndefined,
            JsPropertyFlag_Default);
        jsDefineNamed(realm, array, "indices", jsCellValue(indices), JsPropertyFlag_Default);
    }
    return array;
}

// GetSubstitution (ecma262/#sec-getsubstitution): a replacement template with its $ patterns filled from a match.
bool substitute(JsRealm* realm, const JsString* matched, const JsString* string, uint32_t position,
        const PrJsValue* captures, uint32_t captureCount, PrJsValue namedCaptures, const JsString* replacement,
        JsStringBuilder* out) {
    // The $ patterns are ASCII, so the template is read by bytes, and the text between patterns copies whole.
    PrStringView text = jsStringView(replacement);
    const char* units = text.data;
    size_t length = text.size;
    uint32_t tail = position + matched->length;
    size_t run = 0;
    // Once a $< finds no > after it, none after it can, so that each part of the template is read once.
    bool unclosed = false;
    for (size_t i = 0; i < length; ++i) {
        char c = units[i];
        if (c != '$' || i + 1 >= length)
            continue;
        out->appendText({units + run, i - run});
        run = i;
        char next = units[i + 1];
        if (next == '$') {
            out->appendAscii("$");
            run = ++i + 1;
        } else if (next == '&') {
            out->append(matched);
            run = ++i + 1;
        } else if (next == '`') {
            out->appendSlice(string, 0, position);
            run = ++i + 1;
        } else if (next == '\'') {
            if (tail < string->length)
                out->appendSlice(string, tail, string->length);
            run = ++i + 1;
        } else if (next >= '0' && next <= '9') {
            // $n or $nn: the longest that names a capture, as two digits first.
            uint32_t one = uint32_t(next - '0');
            bool twoDigits = i + 2 < length && units[i + 2] >= '0' && units[i + 2] <= '9';
            uint32_t two = twoDigits ? one * 10 + uint32_t(units[i + 2] - '0') : 0;
            uint32_t index = 0;
            uint32_t digits = 0;
            if (two >= 1 && two <= captureCount) {
                index = two;
                digits = 2;
            } else if (one >= 1 && one <= captureCount) {
                index = one;
                digits = 1;
            }
            if (digits == 0)
                continue;
            if (const JsString* capture = jsStringOf(captures[index - 1]))
                out->append(capture);
            i += digits;
            run = i + 1;
        } else if (next == '<' && !jsIsUndefined(namedCaptures) && !unclosed) {
            size_t close = i + 2;
            while (close < length && units[close] != '>')
                ++close;
            if (close >= length) {
                unclosed = true;
                continue;
            }
            JsString* name = jsStringFromText(realm->heap, {units + i + 2, close - i - 2});
            PrJsValue value = kJsUndefined;
            if (!jsGet(realm, namedCaptures, jsKeyOf(realm->heap, name), &value))
                return false;
            if (!jsIsUndefined(value)) {
                JsString* capture = nullptr;
                if (!jsToString(realm, value, &capture))
                    return false;
                out->append(capture);
            }
            i = close;
            run = i + 1;
        }
    }
    out->appendText({units + run, length - run});
    return true;
}

// The replacement of one match: the function's result, or the template filled.
bool replacementOf(JsCallInfo* call, PrJsValue replace, const JsString* matched, JsString* string, uint32_t position,
        const PrJsValue* captures, uint32_t captureCount, PrJsValue namedCaptures, JsStringBuilder* out) {
    JsRealm* realm = call->realm;
    JsObject* function = jsObjectOf(replace);
    if (function != nullptr && jsIsCallable(function)) {
        RawArray<PrJsValue> args{};
        args.push(jsCellValue(matched));
        args.append(captures, captureCount);
        args.push(jsNumber(position));
        args.push(jsCellValue(string));
        if (!jsIsUndefined(namedCaptures))
            args.push(namedCaptures);
        PrJsValue value = kJsUndefined;
        JsString* replacement = nullptr;
        bool ok = jsCall(realm, replace, kJsUndefined, args.data, args.count, &value) &&
            jsToString(realm, value, &replacement);
        args.reset();
        if (ok)
            out->append(replacement);
        return ok;
    }
    JsString* replacement = nullptr;
    return jsToString(realm, replace, &replacement) &&
        substitute(realm, matched, string, position, captures, captureCount, namedCaptures, replacement, out);
}

// RegExp.prototype[%Symbol.replace%]'s steps (ecma262/#sec-regexp.prototype-%symbol.replace%) for a RegExp that script
// has not changed (pristineRegExp), which runs the pattern itself: each match, or the first, replaced. The matches are
// all found before a replacement runs, as the steps collect every result first, so a function cannot see them found.
// Each match's values, as its result would hold them, are made as it is found, from the pattern that found it: reading
// lastIndex can compile another pattern into the RegExp between matches.
bool replaceRegExp(JsCallInfo* call, JsInternalObject* regexp, JsString* string, PrJsValue replace) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    bool global = (regexp->magic & JsRegExpFlag_Global) != 0;
    bool unicode = (regexp->magic & (JsRegExpFlag_Unicode | JsRegExpFlag_UnicodeSets)) != 0;
    if (global && !setLastIndex(realm, regexp, 0))
        return false;
    // A match: where its values start, the text that it matched, its groups', and its named groups, and how many groups
    // its pattern has.
    struct Found {
        PrRegexGroup whole;
        uint32_t value;
        uint32_t groupCount;
    };
    RawArray<Found> found{};
    RawArray<PrJsValue> values{};
    Match match = {};
    bool ok = true;
    for (;;) {
        bool matched = false;
        ok = execute(realm, regexp, string, &match, &matched);
        if (!ok || !matched)
            break;
        uint32_t groupCount = prRegexGroupCount(regexp->regex);
        PR_ASSERT(match.groups.count >= groupCount);
        found.push({match.groups.data[0], values.count, groupCount});
        for (uint32_t g = 0; g < groupCount; ++g)
            values.push(groupValue(heap, string, match.groups.data[g]));
        values.push(namedGroups(realm, regexp, string, match.groups.data));
        if (!global)
            break;
        PrRegexGroup whole = match.groups.data[0];
        if (whole.start == whole.end) {
            uint64_t lastIndex = 0;
            ok = lastIndexOf(realm, regexp, &lastIndex) &&
                setLastIndex(realm, regexp, double(advance(string, lastIndex, unicode)));
            if (!ok)
                break;
        }
    }
    match.groups.reset();
    JsStringBuilder out{.limit = realm->heap->maxStringLength};
    uint32_t next = 0;
    // A result past the longest string stops the replacing, which then throws.
    for (uint32_t i = 0; ok && i < found.count && !out.tooLong; ++i) {
        const Found& each = found.data[i];
        const PrJsValue* matchValues = values.data + each.value;
        JsStringBuilder replacement{};
        ok = replacementOf(call, replace, jsStringOf(matchValues[0]), string, each.whole.start, matchValues + 1,
            each.groupCount - 1, matchValues[each.groupCount], &replacement);
        if (ok && each.whole.start >= next) {
            out.appendSlice(string, next, each.whole.start);
            out.appendText({replacement.text.data, replacement.text.size}, replacement.length);
            next = each.whole.end;
        }
        replacement.reset();
    }
    if (ok) {
        out.appendSlice(string, next, string->length);
        ok = out.finish(call->realm, &call->result);
    }
    found.reset();
    values.reset();
    out.reset();
    return ok;
}

bool thisString(JsCallInfo* call, JsString** out) {
    if (jsIsNullish(call->receiver))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "a string method's receiver is undefined or null");
    return jsToString(call->realm, call->receiver, out);
}

bool thisRegExp(JsCallInfo* call, JsInternalObject** out) {
    *out = regExpOf(call->receiver);
    if (*out == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a RegExp");
    return true;
}

// The receiver of a method of RegExp.prototype that works on any object, as the methods of the well-known symbols do.
bool thisObject(JsCallInfo* call, JsObject** out) {
    *out = jsObjectOf(call->receiver);
    if (*out == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not an object");
    return true;
}

// The builtins of RegExp.prototype that pristineRegExp compares members with.
bool regExpExec(JsCallInfo* call);
bool regExpFlags(JsCallInfo* call);
bool regExpFlag(JsCallInfo* call);
bool regExpSymbolMatch(JsCallInfo* call);

// Whether the prototype's own property `key` is still the builtin that the realm made, whose function is `fn` with
// `magic`: the value of a method, or the getter of an accessor.
bool builtinMember(JsHeap* heap, JsObject* prototype, JsKey key, JsNativeFn fn, uint32_t magic) {
    JsProperty property = jsFindOwn(heap, prototype, key);
    if (property.value == nullptr)
        return false;
    PrJsValue value = *property.value;
    if ((property.flags & JsPropertyFlag_Accessor) != 0)
        value = static_cast<JsAccessor*>(jsCellOf(value))->getter;
    JsObject* object = jsObjectOf(value);
    if (object == nullptr || object->objectClass != JsObjectClass_Native)
        return false;
    const JsNativeObject* native = jsAs<JsNativeObject>(object);
    return native->native == fn && native->magic == magic;
}

// The RegExp that `value` is, if script has changed neither it nor what the methods of the well-known symbols read of
// RegExp.prototype: its one own property is a writable lastIndex, and its prototype's exec, flags, flag getters and
// Symbol.match are the builtins. The steps of those methods read only what such a RegExp's builtins give, so its
// methods run the pattern themselves, as the steps' results would.
JsInternalObject* PR_NULLABLE pristineRegExp(JsRealm* realm, PrJsValue value) {
    JsHeap* heap = realm->heap;
    JsInternalObject* regexp = regExpOf(value);
    if (regexp == nullptr || regexp->proto != realm->regExpPrototype || regexp->shape == nullptr ||
            regexp->shape->count != 1 || regexp->store != nullptr)
        return nullptr;
    JsProperty lastIndex = jsFindOwn(heap, regexp, lastIndexKey(heap));
    if (lastIndex.value == nullptr || lastIndex.flags != JsPropertyFlag_Writable)
        return nullptr;
    JsObject* prototype = realm->regExpPrototype;
    if (!builtinMember(heap, prototype, jsKeyName(heap->nameExec), regExpExec, 0) ||
            !builtinMember(heap, prototype, jsKeyName(heap->nameFlags), regExpFlags, 0) ||
            !builtinMember(heap, prototype, jsWellKnownKey(heap, JsWellKnown_Match), regExpSymbolMatch, 0))
        return nullptr;
    for (uint32_t i = 0; i < 8; ++i) {
        if (!builtinMember(heap, prototype, jsKeyName(heap->nameRegExpFlags[i]), regExpFlag, kFlagBits[i]))
            return nullptr;
    }
    return regexp;
}

// ToString of an object's flags, as the methods of the well-known symbols read them.
bool flagsOf(JsRealm* realm, PrJsValue rx, JsString** out) {
    PrJsValue value = kJsUndefined;
    return jsGet(realm, rx, jsKeyName(realm->heap->nameFlags), &value) && jsToString(realm, value, out);
}

bool hasFlag(const JsString* flags, char letter) {
    PrStringView letters = jsStringView(flags);
    return prStringFindByte(letters, letter) != letters.size;
}

// ToString of a result's "0", the text that it matched.
bool matchedOf(JsRealm* realm, PrJsValue result, JsString** out) {
    PrJsValue value = kJsUndefined;
    return jsGet(realm, result, jsKeyIndex(0), &value) && jsToString(realm, value, out);
}

// Moves an object's lastIndex past the element there, as the global steps do after an empty match: AdvanceStringIndex
// (ecma262/#sec-advancestringindex) of ToLength of it.
bool advanceLastIndex(JsRealm* realm, JsObject* rx, const JsString* string, bool unicode) {
    uint64_t lastIndex = 0;
    return lastIndexOf(realm, rx, &lastIndex) && setLastIndex(realm, rx, double(advance(string, lastIndex, unicode)));
}

// The method of a String method's argument that the symbol names, which the method calls with its receiver, and with
// `extra` too unless it is null, as the language passes a search to Symbol.match (ecma262/#sec-symbol.match),
// Symbol.replace (ecma262/#sec-symbol.replace), Symbol.search (ecma262/#sec-symbol.search) and Symbol.split
// (ecma262/#sec-symbol.split). Only an object has one, so a primitive's prototype is not asked. Writes whether there is
// one.
bool dispatch(JsCallInfo* call, JsWellKnown symbol, const PrJsValue* PR_NULLABLE extra, bool* handled) {
    *handled = false;
    PrJsValue argument = jsArg(call, 0);
    if (jsObjectOf(argument) == nullptr)
        return true;
    PrJsValue method = kJsUndefined;
    if (!jsGetMethod(call->realm, argument, jsWellKnownKey(call->heap, symbol), &method))
        return false;
    if (jsIsUndefined(method))
        return true;
    *handled = true;
    PrJsValue args[2] = {call->receiver, extra != nullptr ? *extra : kJsUndefined};
    return jsCall(call->realm, method, argument, args, extra != nullptr ? 2 : 1, &call->result);
}

// The search of String.prototype.match (ecma262/#sec-string.prototype.match) and String.prototype.search
// (ecma262/#sec-string.prototype.search) when their argument has no method of its own: a RegExp of it, whose method the
// symbol names runs with the receiver's string.
bool searchWithRegExp(JsCallInfo* call, JsWellKnown symbol) {
    JsString* string = nullptr;
    if (!thisString(call, &string))
        return false;
    JsString* pattern = nullptr;
    if (jsIsUndefined(jsArg(call, 0)))
        pattern = text(call->heap, "");
    else if (!jsToString(call->realm, jsArg(call, 0), &pattern))
        return false;
    JsInternalObject* regexp = nullptr;
    if (!jsRegExpCreate(call->realm, pattern, 0, &regexp))
        return false;
    PrJsValue method = kJsUndefined;
    PrJsValue argument = jsCellValue(string);
    return jsGet(call->realm, jsCellValue(regexp), jsWellKnownKey(call->heap, symbol), &method) &&
        jsCall(call->realm, method, jsCellValue(regexp), &argument, 1, &call->result);
}

// The flags of a RegExp's string iterator.
enum {
    JsRegExpIteratorFlag_Global = 1 << 0,
    JsRegExpIteratorFlag_Unicode = 1 << 1,
};
typedef uint8_t JsRegExpIteratorFlags;

// RegExpExec (ecma262/#sec-regexpexec): the matcher's exec, which a subclass may replace, or the builtin's for a RegExp
// whose exec is not a function. Writes the match, an object, or null.
bool regExpExecAbstract(JsRealm* realm, PrJsValue matcher, JsString* string, PrJsValue* out) {
    PrJsValue exec = kJsUndefined;
    if (!jsGet(realm, matcher, jsKeyName(realm->heap->nameExec), &exec))
        return false;
    JsObject* function = jsObjectOf(exec);
    if (function != nullptr && jsIsCallable(function)) {
        PrJsValue argument = jsCellValue(string);
        if (!jsCall(realm, exec, matcher, &argument, 1, out))
            return false;
        return jsIsNull(*out) || jsObjectOf(*out) != nullptr ||
            jsThrow(realm, PrJsErrorKind_TypeError, "exec returned what is neither an object nor null");
    }
    JsInternalObject* regexp = regExpOf(matcher);
    if (regexp == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the matcher is not a RegExp");
    Match match = {};
    bool matched = false;
    bool ok = execute(realm, regexp, string, &match, &matched);
    if (ok)
        *out = matched ? jsCellValue(matchArray(realm, regexp, string, match)) : kJsNull;
    match.groups.reset();
    return ok;
}

// The check of String.prototype.replaceAll (ecma262/#sec-string.prototype.replaceall) and String.prototype.matchAll
// (ecma262/#sec-string.prototype.matchall): an argument that is a RegExp must be global.
bool requireGlobal(JsCallInfo* call, PrStringView method) {
    JsRealm* realm = call->realm;
    bool regexp = false;
    if (!jsIsRegExp(realm, jsArg(call, 0), &regexp))
        return false;
    if (!regexp)
        return true;
    PrJsValue flags = kJsUndefined;
    JsString* letters = nullptr;
    if (!jsGetNamed(realm, jsArg(call, 0), "flags", &flags))
        return false;
    if (jsIsNullish(flags))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a RegExp's flags are undefined or null");
    if (!jsToString(realm, flags, &letters))
        return false;
    if (prStringFindByte(jsStringView(letters), 'g') != letters->size)
        return true;
    PrRawString message = prRawStringCopy(method);
    prRawStringAppend(&message, " takes a global RegExp");
    bool thrown = jsThrow(realm, PrJsErrorKind_TypeError, prRawStringView(&message));
    prRawStringReset(&message);
    return thrown;
}

// String.prototype.replace (ecma262/#sec-string.prototype.replace) and String.prototype.replaceAll
// (ecma262/#sec-string.prototype.replaceall), by the magic: 0 and 1.
bool stringReplace(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    bool all = call->callee->magic == 1;
    if (jsIsNullish(call->receiver))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a string method's receiver is undefined or null");
    PrJsValue replace = jsArg(call, 1);
    if (all && !requireGlobal(call, "replaceAll"))
        return false;
    bool handled = false;
    if (!dispatch(call, JsWellKnown_Replace, &replace, &handled))
        return false;
    if (handled)
        return true;
    JsString* string = nullptr;
    JsString* pattern = nullptr;
    if (!thisString(call, &string) || !jsToString(realm, jsArg(call, 0), &pattern))
        return false;
    JsObject* function = jsObjectOf(replace);
    if (function == nullptr || !jsIsCallable(function)) {
        JsString* replacement = nullptr;
        if (!jsToString(realm, replace, &replacement))
            return false;
        replace = jsCellValue(replacement);
    }
    JsStringBuilder out{.limit = realm->heap->maxStringLength};
    uint32_t next = 0;
    bool ok = true;
    // A result past the longest string stops the replacing, which then throws, and an interrupt stops it too.
    for (uint32_t found = jsStringFind(string, pattern, 0); found != kJsNone && ok && !out.tooLong;) {
        out.appendSlice(string, next, found);
        ok = jsCheckInterrupt(realm) && replacementOf(call, replace, pattern, string, found, nullptr, 0, kJsUndefined, &out);
        next = found + pattern->length;
        if (!all)
            break;
        uint32_t from = found + (pattern->length != 0 ? pattern->length : 1);
        found = from <= string->length ? jsStringFind(string, pattern, from) : kJsNone;
    }
    if (ok) {
        out.appendSlice(string, next, string->length);
        ok = out.finish(call->realm, &call->result);
    }
    out.reset();
    return ok;
}

// String.prototype.match (ecma262/#sec-string.prototype.match).
bool stringMatch(JsCallInfo* call) {
    if (jsIsNullish(call->receiver))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "a string method's receiver is undefined or null");
    bool handled = false;
    if (!dispatch(call, JsWellKnown_Match, nullptr, &handled))
        return false;
    return handled || searchWithRegExp(call, JsWellKnown_Match);
}

// String.prototype.search (ecma262/#sec-string.prototype.search).
bool stringSearch(JsCallInfo* call) {
    if (jsIsNullish(call->receiver))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "a string method's receiver is undefined or null");
    bool handled = false;
    if (!dispatch(call, JsWellKnown_Search, nullptr, &handled))
        return false;
    return handled || searchWithRegExp(call, JsWellKnown_Search);
}

// String.prototype.matchAll (ecma262/#sec-string.prototype.matchall): an iterator of the matches of its argument's
// Symbol.matchAll (ecma262/#sec-symbol.matchall), or of a global RegExp of it.
bool stringMatchAll(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    if (jsIsNullish(call->receiver))
        return jsThrow(realm, PrJsErrorKind_TypeError, "matchAll's receiver is undefined or null");
    PrJsValue pattern = jsArg(call, 0);
    if (jsObjectOf(pattern) != nullptr) {
        PrJsValue matcher = kJsUndefined;
        if (!requireGlobal(call, "matchAll") ||
                !jsGetMethod(realm, pattern, jsWellKnownKey(heap, JsWellKnown_MatchAll), &matcher))
            return false;
        if (!jsIsUndefined(matcher))
            return jsCall(realm, matcher, pattern, &call->receiver, 1, &call->result);
    }
    JsString* string = nullptr;
    JsString* source = nullptr;
    if (!jsToString(realm, call->receiver, &string))
        return false;
    if (jsIsUndefined(pattern))
        source = text(heap, "");
    else if (!jsToString(realm, pattern, &source))
        return false;
    JsInternalObject* regexp = nullptr;
    PrJsValue method = kJsUndefined;
    PrJsValue argument = jsCellValue(string);
    return jsRegExpCreate(realm, source, JsRegExpFlag_Global, &regexp) &&
        jsGet(realm, jsCellValue(regexp), jsWellKnownKey(heap, JsWellKnown_MatchAll), &method) &&
        jsCall(realm, method, jsCellValue(regexp), &argument, 1, &call->result);
}

// The limit of split: ToUint32 (ecma262/#sec-touint32) of the argument, or 2^32 - 1 if it is undefined.
bool limitOf(JsRealm* realm, PrJsValue value, uint32_t* out) {
    *out = 0xffffffffu;
    if (jsIsUndefined(value))
        return true;
    double number = 0;
    if (!jsToNumber(realm, value, &number))
        return false;
    int32_t bits = 0;
    jsToInt32(realm, jsNumber(number), &bits);
    *out = uint32_t(bits);
    return true;
}

// String.prototype.split (ecma262/#sec-string.prototype.split).
bool stringSplit(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    if (jsIsNullish(call->receiver))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a string method's receiver is undefined or null");
    bool handled = false;
    PrJsValue limitValue = jsArg(call, 1);
    if (!dispatch(call, JsWellKnown_Split, &limitValue, &handled))
        return false;
    if (handled)
        return true;
    JsString* string = nullptr;
    uint32_t limit = 0;
    if (!thisString(call, &string) || !limitOf(realm, jsArg(call, 1), &limit))
        return false;
    JsArrayObject* array = jsArrayCreate(heap, realm, 0);
    call->result = jsCellValue(array);
    JsString* separator = nullptr;
    if (!jsIsUndefined(jsArg(call, 0)) && !jsToString(realm, jsArg(call, 0), &separator))
        return false;
    if (limit == 0)
        return true;
    if (separator == nullptr) {
        jsArrayPush(array, jsCellValue(string));
        return true;
    }
    if (separator->length == 0) {
        for (uint32_t i = 0; i < string->length && array->length < limit; ++i)
            jsArrayPush(array, jsCellValue(jsStringSlice(heap, string, i, i + 1)));
        return true;
    }
    uint32_t start = 0;
    while (array->length < limit) {
        uint32_t found = jsStringFind(string, separator, start);
        if (found == kJsNone) {
            jsArrayPush(array, jsCellValue(jsStringSlice(heap, string, start, string->length)));
            break;
        }
        jsArrayPush(array, jsCellValue(jsStringSlice(heap, string, start, found)));
        start = found + separator->length;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// RegExp.prototype's (ecma262/#sec-regexp.prototype) methods of the well-known symbols, which String's methods call

// RegExp.prototype[%Symbol.match%] (ecma262/#sec-regexp.prototype-%symbol.match%): the first match, or every match's
// text if the flags are global.
bool regExpSymbolMatch(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsObject* rx = nullptr;
    JsString* string = nullptr;
    if (!thisObject(call, &rx) || !jsToString(realm, jsArg(call, 0), &string))
        return false;
    JsInternalObject* regexp = pristineRegExp(realm, call->receiver);
    bool global = false;
    bool unicode = false;
    if (regexp != nullptr) {
        global = (regexp->magic & JsRegExpFlag_Global) != 0;
        unicode = (regexp->magic & (JsRegExpFlag_Unicode | JsRegExpFlag_UnicodeSets)) != 0;
    } else {
        JsString* flags = nullptr;
        if (!flagsOf(realm, call->receiver, &flags))
            return false;
        global = hasFlag(flags, 'g');
        unicode = hasFlag(flags, 'u') || hasFlag(flags, 'v');
    }
    Match match = {};
    bool ok = true;
    if (!global) {
        if (regexp == nullptr)
            return regExpExecAbstract(realm, call->receiver, string, &call->result);
        bool matched = false;
        ok = execute(realm, regexp, string, &match, &matched);
        if (ok)
            call->result = matched ? jsCellValue(matchArray(realm, regexp, string, match)) : kJsNull;
        match.groups.reset();
        return ok;
    }
    JsArrayObject* array = nullptr;
    ok = setLastIndex(realm, rx, 0);
    while (ok) {
        JsString* matched = nullptr;
        if (regexp != nullptr) {
            bool found = false;
            ok = execute(realm, regexp, string, &match, &found);
            if (!ok || !found)
                break;
            PrRegexGroup whole = match.groups.data[0];
            matched = jsStringSlice(heap, string, whole.start, whole.end);
        } else {
            PrJsValue result = kJsUndefined;
            ok = regExpExecAbstract(realm, call->receiver, string, &result);
            if (!ok || jsIsNull(result))
                break;
            ok = matchedOf(realm, result, &matched);
            if (!ok)
                break;
        }
        if (array == nullptr)
            array = jsArrayCreate(heap, realm, 0);
        jsArrayPush(array, jsCellValue(matched));
        if (matched->length == 0)
            ok = advanceLastIndex(realm, rx, string, unicode);
    }
    match.groups.reset();
    if (ok)
        call->result = array != nullptr ? jsCellValue(array) : kJsNull;
    return ok;
}

// RegExp.prototype[%Symbol.matchAll%] (ecma262/#sec-regexp-prototype-%symbol.matchall%): an iterator of a copy of the
// RegExp, which its species makes with its flags and lastIndex.
bool regExpSymbolMatchAll(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (jsObjectOf(call->receiver) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "Symbol.matchAll's receiver is not an object");
    JsString* string = nullptr;
    PrJsValue constructor = kJsUndefined;
    PrJsValue flagsValue = kJsUndefined;
    JsString* flags = nullptr;
    if (!jsToString(realm, jsArg(call, 0), &string) ||
            !jsSpeciesConstructor(realm, call->receiver, jsCellValue(realm->regExpConstructor), &constructor) ||
            !jsGetNamed(realm, call->receiver, "flags", &flagsValue) || !jsToString(realm, flagsValue, &flags))
        return false;
    PrJsValue args[2] = {call->receiver, jsCellValue(flags)};
    PrJsValue made = kJsUndefined;
    if (!jsConstruct(realm, constructor, args, 2, constructor, &made))
        return false;
    JsObject* matcher = jsObjectOf(made);
    uint64_t lastIndex = 0;
    if (matcher == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the species made what is not an object");
    if (!lastIndexOf(realm, jsObjectOf(call->receiver), &lastIndex) || !setLastIndex(realm, matcher, double(lastIndex)))
        return false;
    PrStringView letters = jsStringView(flags);
    JsRegExpIteratorFlags iteratorFlags = 0;
    if (prStringFindByte(letters, 'g') != letters.size)
        iteratorFlags |= JsRegExpIteratorFlag_Global;
    if (prStringFindByte(letters, 'u') != letters.size || prStringFindByte(letters, 'v') != letters.size)
        iteratorFlags |= JsRegExpIteratorFlag_Unicode;
    JsInternalObject* iterator = jsObjectCreateAs<JsInternalObject>(call->heap, realm->regExpStringIteratorPrototype,
        JsObjectClass_RegExpStringIterator);
    iterator->target = matcher;
    iterator->primitive = jsCellValue(string);
    iterator->magic = iteratorFlags;
    return result(call, jsCellValue(iterator));
}

// %RegExpStringIteratorPrototype%.next (ecma262/#sec-%regexpstringiteratorprototype%.next): the next match. A global
// matcher's iterator goes on past a match, and past an empty one advances lastIndex, and any other's is done after its
// first.
bool regExpStringIteratorNext(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* receiver = jsObjectOf(call->receiver);
    if (receiver == nullptr || receiver->objectClass != JsObjectClass_RegExpStringIterator)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a RegExp's string iterator");
    JsInternalObject* iterator = jsAs<JsInternalObject>(receiver);
    JsObject* matcher = iterator->target;
    if (matcher == nullptr)
        return result(call, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
    // The matcher's exec may end the iterator, which then no longer holds it.
    jsScopeKeep(realm->heap, jsCellValue(matcher));
    JsString* string = jsStringOf(iterator->primitive);
    PrJsValue match = kJsUndefined;
    if (!regExpExecAbstract(realm, jsCellValue(matcher), string, &match))
        return false;
    if (jsIsNull(match)) {
        iterator->target = nullptr;
        return result(call, jsCellValue(jsIterResult(realm, kJsUndefined, true)));
    }
    if ((iterator->magic & JsRegExpIteratorFlag_Global) == 0) {
        iterator->target = nullptr;
        return result(call, jsCellValue(jsIterResult(realm, match, false)));
    }
    PrJsValue whole = kJsUndefined;
    JsString* matched = nullptr;
    if (!jsGet(realm, match, jsKeyIndex(0), &whole) || !jsToString(realm, whole, &matched))
        return false;
    if (matched->length == 0) {
        uint64_t lastIndex = 0;
        bool unicode = (iterator->magic & JsRegExpIteratorFlag_Unicode) != 0;
        if (!lastIndexOf(realm, matcher, &lastIndex) ||
                !setLastIndex(realm, matcher, double(advance(string, lastIndex, unicode))))
            return false;
    }
    return result(call, jsCellValue(jsIterResult(realm, match, false)));
}

// RegExp.prototype[%Symbol.replace%] (ecma262/#sec-regexp.prototype-%symbol.replace%): each match, or the first,
// replaced, as the results of the receiver's exec give them.
bool regExpSymbolReplace(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsObject* rx = nullptr;
    JsString* string = nullptr;
    if (!thisObject(call, &rx) || !jsToString(realm, jsArg(call, 0), &string))
        return false;
    PrJsValue replace = jsArg(call, 1);
    JsObject* replaceFunction = jsObjectOf(replace);
    bool functional = replaceFunction != nullptr && jsIsCallable(replaceFunction);
    if (!functional) {
        JsString* replacement = nullptr;
        if (!jsToString(realm, replace, &replacement))
            return false;
        replace = jsCellValue(replacement);
    }
    if (JsInternalObject* regexp = pristineRegExp(realm, call->receiver))
        return replaceRegExp(call, regexp, string, replace);
    JsString* flags = nullptr;
    if (!flagsOf(realm, call->receiver, &flags))
        return false;
    bool global = hasFlag(flags, 'g');
    bool unicode = hasFlag(flags, 'u') || hasFlag(flags, 'v');
    if (global && !setLastIndex(realm, rx, 0))
        return false;
    RawArray<PrJsValue> results{};
    bool ok = true;
    for (;;) {
        PrJsValue result = kJsUndefined;
        ok = regExpExecAbstract(realm, call->receiver, string, &result);
        if (!ok || jsIsNull(result))
            break;
        results.push(result);
        if (!global)
            break;
        JsString* matched = nullptr;
        ok = matchedOf(realm, result, &matched) && (matched->length != 0 || advanceLastIndex(realm, rx, string, unicode));
        if (!ok)
            break;
    }
    JsStringBuilder out{.limit = realm->heap->maxStringLength};
    RawArray<PrJsValue> captures{};
    uint32_t next = 0;
    // A result past the longest string stops the replacing, which then throws.
    for (uint32_t i = 0; ok && i < results.count && !out.tooLong; ++i) {
        PrJsValue result = results.data[i];
        uint64_t length = 0;
        JsString* matched = nullptr;
        PrJsValue index = kJsUndefined;
        double position = 0;
        ok = jsLengthOfArrayLike(realm, jsObjectOf(result), &length) && matchedOf(realm, result, &matched) &&
            jsGet(realm, result, jsKeyName(realm->heap->nameIndex), &index) && jsToNumber(realm, index, &position);
        captures.clear();
        for (uint64_t n = 1; ok && n < length; ++n) {
            PrJsValue capture = kJsUndefined;
            JsString* captured = nullptr;
            ok = jsGet(realm, result, jsKeyOfIndex(heap, n), &capture) &&
                (jsIsUndefined(capture) || jsToString(realm, capture, &captured));
            captures.push(captured != nullptr ? jsCellValue(captured) : kJsUndefined);
        }
        PrJsValue named = kJsUndefined;
        ok = ok && jsGet(realm, result, jsKeyName(realm->heap->nameGroups), &named);
        if (ok && !functional && !jsIsUndefined(named)) {
            JsObject* namedObject = nullptr;
            ok = jsToObject(realm, named, &namedObject);
            named = ok ? jsCellValue(namedObject) : kJsUndefined;
        }
        if (!ok)
            break;
        position = jsToIntegerOrInfinity(position);
        uint32_t at = position <= 0 ? 0 : position >= string->length ? string->length : uint32_t(position);
        JsStringBuilder replacement{};
        ok = replacementOf(call, replace, matched, string, at, captures.data, captures.count, named, &replacement);
        if (ok && at >= next) {
            out.appendSlice(string, next, at);
            out.appendText({replacement.text.data, replacement.text.size}, replacement.length);
            next = at + matched->length;
        }
        replacement.reset();
    }
    if (ok) {
        if (next < string->length)
            out.appendSlice(string, next, string->length);
        ok = out.finish(call->realm, &call->result);
    }
    results.reset();
    captures.reset();
    out.reset();
    return ok;
}

// RegExp.prototype[%Symbol.search%] (ecma262/#sec-regexp.prototype-%symbol.search%): the index of the first match, or
// -1, with lastIndex as it was.
bool regExpSymbolSearch(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsObject* rx = nullptr;
    JsString* string = nullptr;
    if (!thisObject(call, &rx) || !jsToString(realm, jsArg(call, 0), &string))
        return false;
    PrJsValue previous = kJsUndefined;
    if (!jsGet(realm, call->receiver, lastIndexKey(heap), &previous))
        return false;
    if (!jsSameValue(previous, jsNumber(0)) && !setLastIndex(realm, rx, 0))
        return false;
    PrJsValue index = jsNumber(-1);
    if (JsInternalObject* regexp = pristineRegExp(realm, call->receiver)) {
        Match match = {};
        bool matched = false;
        bool ok = execute(realm, regexp, string, &match, &matched);
        if (ok && matched)
            index = jsNumber(match.groups.data[0].start);
        match.groups.reset();
        if (!ok)
            return false;
    } else {
        PrJsValue result = kJsUndefined;
        if (!regExpExecAbstract(realm, call->receiver, string, &result))
            return false;
        if (!jsIsNull(result) && !jsGet(realm, result, jsKeyName(realm->heap->nameIndex), &index))
            return false;
    }
    PrJsValue current = kJsUndefined;
    if (!jsGet(realm, call->receiver, lastIndexKey(heap), &current))
        return false;
    if (!jsSameValue(current, previous) && !jsSet(realm, call->receiver, lastIndexKey(heap), previous, true))
        return false;
    return result(call, index);
}

// RegExp.prototype[%Symbol.split%] (ecma262/#sec-regexp.prototype-%symbol.split%): a sticky copy of the receiver, which
// its species makes, runs at each index, and the text between its matches and their groups are the parts.
bool regExpSymbolSplit(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsObject* rx = nullptr;
    JsString* string = nullptr;
    PrJsValue constructor = kJsUndefined;
    if (!thisObject(call, &rx) || !jsToString(realm, jsArg(call, 0), &string) ||
            !jsSpeciesConstructor(realm, call->receiver, jsCellValue(realm->regExpConstructor), &constructor))
        return false;
    // The splitter is made before the limit is read, whose conversion may run script that changes the receiver, so a
    // limit that is an object takes the steps' own splitter.
    JsInternalObject* regexp = nullptr;
    if (jsObjectOf(constructor) == realm->regExpConstructor && jsObjectOf(jsArg(call, 1)) == nullptr)
        regexp = pristineRegExp(realm, call->receiver);
    JsObject* splitter = nullptr;
    bool unicode = false;
    if (regexp != nullptr) {
        unicode = (regexp->magic & (JsRegExpFlag_Unicode | JsRegExpFlag_UnicodeSets)) != 0;
    } else {
        JsString* flags = nullptr;
        if (!flagsOf(realm, call->receiver, &flags))
            return false;
        unicode = hasFlag(flags, 'u') || hasFlag(flags, 'v');
        if (!hasFlag(flags, 'y'))
            flags = jsStringAffix(heap, "", flags, "y");
        PrJsValue args[2] = {call->receiver, jsCellValue(flags)};
        PrJsValue made = kJsUndefined;
        if (!jsConstruct(realm, constructor, args, 2, constructor, &made))
            return false;
        splitter = jsObjectOf(made);
    }
    uint32_t limit = 0;
    if (!limitOf(realm, jsArg(call, 1), &limit))
        return false;
    JsArrayObject* array = jsArrayCreate(heap, realm, 0);
    call->result = jsCellValue(array);
    if (limit == 0)
        return true;
    // Runs the splitter at `q`, and writes where its match ends, or kJsNone if it does not match there.
    Match match = {};
    PrJsValue result = kJsUndefined;
    auto matchAt = [&](uint32_t q, uint32_t* end) {
        *end = kJsNone;
        if (regexp != nullptr) {
            bool matched = false;
            if (!search(realm, regexp, string, q, true, &match, &matched))
                return false;
            // The splitter that the steps make is the realm's %RegExp%'s, whose matches the legacy properties hear.
            if (matched) {
                *end = match.groups.data[0].end;
                noteLegacyMatch(realm, true, string, match.groups);
            }
            return true;
        }
        uint64_t lastIndex = 0;
        if (!setLastIndex(realm, splitter, q) || !regExpExecAbstract(realm, jsCellValue(splitter), string, &result))
            return false;
        if (jsIsNull(result))
            return true;
        if (!lastIndexOf(realm, splitter, &lastIndex))
            return false;
        *end = lastIndex < string->length ? uint32_t(lastIndex) : string->length;
        return true;
    };
    // Appends the groups of the match at `q` until the array reaches the limit.
    auto appendCaptures = [&]() {
        if (regexp != nullptr) {
            for (uint32_t g = 1; g < match.groups.count && array->length < limit; ++g)
                jsArrayPush(array, groupValue(heap, string, match.groups.data[g]));
            return true;
        }
        uint64_t length = 0;
        if (!jsLengthOfArrayLike(realm, jsObjectOf(result), &length))
            return false;
        for (uint64_t i = 1; i < length && array->length < limit; ++i) {
            PrJsValue capture = kJsUndefined;
            if (!jsGet(realm, result, jsKeyOfIndex(heap, i), &capture))
                return false;
            jsArrayPush(array, capture);
        }
        return true;
    };
    bool ok = true;
    uint32_t end = kJsNone;
    if (string->length == 0) {
        ok = matchAt(0, &end);
        if (ok && end == kJsNone)
            jsArrayPush(array, jsCellValue(string));
        match.groups.reset();
        return ok;
    }
    uint32_t p = 0;
    for (uint32_t q = 0; q < string->length && ok;) {
        ok = matchAt(q, &end);
        if (!ok)
            break;
        if (end == kJsNone || end == p) {
            q = uint32_t(advance(string, q, unicode));
            continue;
        }
        jsArrayPush(array, jsCellValue(jsStringSlice(heap, string, p, q)));
        if (array->length == limit)
            break;
        p = end;
        ok = appendCaptures();
        if (!ok || array->length == limit)
            break;
        q = p;
    }
    if (ok && array->length < limit)
        jsArrayPush(array, jsCellValue(jsStringSlice(heap, string, p, string->length)));
    match.groups.reset();
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// RegExp

// RegExp (ecma262/#sec-regexp-pattern-flags).
bool regExpConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    PrJsValue pattern = jsArg(call, 0);
    PrJsValue flagsValue = jsArg(call, 1);
    bool patternIsRegExp = false;
    if (!jsIsRegExp(realm, pattern, &patternIsRegExp))
        return false;
    PrJsValue newTarget = call->newTarget;
    if (!call->construct) {
        // Called as a function, RegExp(re) is `re` itself, if RegExp is what makes it.
        newTarget = jsCellValue(call->callee);
        if (patternIsRegExp && jsIsUndefined(flagsValue)) {
            PrJsValue patternConstructor = kJsUndefined;
            if (!jsGetNamed(realm, pattern, "constructor", &patternConstructor))
                return false;
            if (jsSameValue(newTarget, patternConstructor))
                return result(call, pattern);
        }
    }
    // The source and flags: a RegExp's own, those that a RegExp-like object gives, or the arguments.
    PrJsValue sourceValue = pattern;
    bool sourceFlags = false;
    JsRegExpFlags flags = 0;
    if (JsInternalObject* source = regExpOf(pattern)) {
        // The prototype's getter may compile the RegExp again, which then no longer holds its source.
        sourceValue = source->primitive;
        jsScopeKeep(realm->heap, sourceValue);
        sourceFlags = jsIsUndefined(flagsValue);
        flags = JsRegExpFlags(source->magic);
    } else if (patternIsRegExp) {
        if (!jsGetNamed(realm, pattern, "source", &sourceValue) ||
                (jsIsUndefined(flagsValue) && !jsGetNamed(realm, pattern, "flags", &flagsValue)))
            return false;
    }
    // RegExpAlloc (ecma262/#sec-regexpalloc) takes the prototype before RegExpInitialize
    // (ecma262/#sec-regexpinitialize) reads the source and flags.
    JsObject* prototype = realm->regExpPrototype;
    auto intrinsic = [](const JsRealm* r) { return r->regExpPrototype; };
    if (!jsPrototypeFromConstructor(realm, newTarget, intrinsic, &prototype))
        return false;
    JsString* patternString = nullptr;
    if (jsIsUndefined(sourceValue))
        patternString = text(heap, "");
    else if (!jsToString(realm, sourceValue, &patternString))
        return false;
    if (!sourceFlags) {
        JsString* flagsString = nullptr;
        if (jsIsUndefined(flagsValue))
            flagsString = text(heap, "");
        else if (!jsToString(realm, flagsValue, &flagsString))
            return false;
        if (!jsRegExpParseFlags(jsStringView(flagsString), &flags))
            return jsThrow(realm, PrJsErrorKind_SyntaxError, "invalid flags of a regular expression");
    }
    JsInternalObject* regexp = nullptr;
    if (!jsRegExpCreate(realm, patternString, flags, &regexp))
        return false;
    jsObjectSetProto(heap, regexp, prototype);
    if (jsObjectOf(newTarget) != realm->regExpConstructor)
        regexp->magic &= ~kRegExpLegacy;
    return result(call, jsCellValue(regexp));
}

// RegExp.prototype.compile (tc39/proposal-regexp-legacy-features, ecma262/#sec-regexp.prototype.compile): the RegExp
// takes another pattern and flags, or another RegExp's, if %RegExp% of the realm of the call made it.
bool regExpCompile(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsInternalObject* regexp = regExpOf(call->receiver);
    if (regexp == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "compile's receiver is not a RegExp");
    if (regexp->realm != realm || (regexp->magic & kRegExpLegacy) == 0)
        return jsThrow(realm, PrJsErrorKind_TypeError, "compile cannot change a RegExp of a subclass or another realm");
    PrJsValue pattern = jsArg(call, 0);
    PrJsValue flagsValue = jsArg(call, 1);
    JsString* patternString = nullptr;
    JsRegExpFlags flags = 0;
    if (const JsInternalObject* source = regExpOf(pattern)) {
        if (!jsIsUndefined(flagsValue))
            return jsThrow(realm, PrJsErrorKind_TypeError, "compile takes no flags with a RegExp");
        patternString = jsStringOf(source->primitive);
        flags = JsRegExpFlags(source->magic);
    } else {
        // RegExpInitialize (ecma262/#sec-regexpinitialize).
        JsString* flagsString = nullptr;
        if (jsIsUndefined(pattern))
            patternString = text(heap, "");
        else if (!jsToString(realm, pattern, &patternString))
            return false;
        if (jsIsUndefined(flagsValue))
            flagsString = text(heap, "");
        else if (!jsToString(realm, flagsValue, &flagsString))
            return false;
        if (!jsRegExpParseFlags(jsStringView(flagsString), &flags))
            return jsThrow(realm, PrJsErrorKind_SyntaxError, "invalid flags of a regular expression");
    }
    PrRegex* regex = nullptr;
    if (jsRegExpCompile(jsStringView(patternString), flags, &regex) != PrStatus_Ok)
        return jsThrow(realm, PrJsErrorKind_SyntaxError, "invalid regular expression");
    prRegexRelease(regexp->regex);
    regexp->regex = regex;
    jsWriteBarrier(regexp);
    regexp->primitive = jsCellValue(patternString);
    regexp->magic = flags | kRegExpLegacy;
    if (!setLastIndex(realm, regexp, 0))
        return false;
    return result(call, jsCellValue(regexp));
}

// The legacy static properties of %RegExp% (tc39/proposal-regexp-legacy-features), by the magic: input, lastMatch,
// lastParen, leftContext, rightContext, then $1 to $9.
enum {
    RegExpStatic_Input,
    RegExpStatic_LastMatch,
    RegExpStatic_LastParen,
    RegExpStatic_LeftContext,
    RegExpStatic_RightContext,
    RegExpStatic_Paren1,
};
typedef uint32_t RegExpStatic;

// GetLegacyRegExpStaticProperty: the property that the magic names, of %RegExp% of the call's realm alone, which throws
// once a match invalidates it.
bool regExpStatic(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    const JsRegExpLegacy& legacy = realm->regExpLegacy;
    if (jsObjectOf(call->receiver) != realm->regExpConstructor)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a legacy RegExp property's receiver is not RegExp");
    uint32_t which = call->callee->magic;
    PrJsValue value = which == RegExpStatic_Input ? legacy.input : legacy.subject;
    if (jsIsHole(value))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a match of another RegExp left the legacy properties empty");
    if (which == RegExpStatic_Input)
        return result(call, value);
    const JsString* subject = jsStringOf(value);
    PrRegexGroup whole = legacy.groups[0];
    PrRegexGroup range = {0, 0};
    if (which == RegExpStatic_LastMatch)
        range = whole;
    else if (which == RegExpStatic_LastParen)
        range = legacy.lastParen;
    else if (which == RegExpStatic_LeftContext && whole.start != kPrRegexGroupNone)
        range = {0, whole.start};
    else if (which == RegExpStatic_RightContext && whole.start != kPrRegexGroupNone)
        range = {whole.end, subject->length};
    else if (which >= RegExpStatic_Paren1)
        range = legacy.groups[which - RegExpStatic_Paren1 + 1];
    if (range.start == kPrRegexGroupNone || range.start == range.end)
        return result(call, jsCellValue(text(heap, "")));
    return result(call, jsCellValue(jsStringSlice(heap, subject, range.start, range.end)));
}

// SetLegacyRegExpStaticProperty: RegExp.input's setter, which takes a string of its value.
bool regExpSetInput(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (jsObjectOf(call->receiver) != realm->regExpConstructor)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a legacy RegExp property's receiver is not RegExp");
    JsString* input = nullptr;
    if (!jsToString(realm, jsArg(call, 0), &input))
        return false;
    realm->regExpLegacy.input = jsCellValue(input);
    return true;
}

// Appends `value` as lowercase hexadecimal digits, `digits` of them.
void appendHex(JsStringBuilder* out, uint32_t value, uint32_t digits) {
    constexpr char kHex[] = "0123456789abcdef";
    for (uint32_t shift = digits * 4; shift != 0; shift -= 4) {
        char digit = kHex[(value >> (shift - 4)) & 0xf];
        out->appendAscii({&digit, 1});
    }
}

// EncodeForRegExpEscape (ecma262/#sec-encodeforregexpescape): a code point as a pattern reads it literally.
void encodeForRegExpEscape(JsStringBuilder* out, uint32_t c) {
    constexpr PrStringView kSyntax = "^$\\.*+?()[]{}|/";
    constexpr PrStringView kControls = "\t\n\v\f\r";
    constexpr PrStringView kControlLetters = "tnvfr";
    constexpr PrStringView kOtherPunctuators = ",-=<>#&!%:;@~'`\"";
    char ascii = c < 0x80 ? char(c) : 0;
    if (ascii != 0 && prStringFindByte(kSyntax, ascii) != kSyntax.size) {
        out->appendAscii("\\");
        out->appendAscii({&ascii, 1});
        return;
    }
    if (size_t control = ascii != 0 ? prStringFindByte(kControls, ascii) : kControls.size; control != kControls.size) {
        out->appendAscii("\\");
        out->appendAscii({kControlLetters.data + control, 1});
        return;
    }
    bool punctuator = ascii != 0 && prStringFindByte(kOtherPunctuators, ascii) != kOtherPunctuators.size;
    if (!punctuator && !jsIsWhiteSpace(c) && !jsIsLineTerminator(c) && !(c >= 0xd800 && c <= 0xdfff)) {
        out->appendCodePoint(c);
        return;
    }
    if (c <= 0xff) {
        out->appendAscii("\\x");
        appendHex(out, c, 2);
        return;
    }
    // A code point past the BMP takes two \u escapes, one for each unit of its pair.
    uint16_t units[2] = {uint16_t(c), 0};
    uint32_t count = 1;
    if (c >= 0x10000) {
        units[0] = uint16_t(0xd800 + ((c - 0x10000) >> 10));
        units[1] = uint16_t(0xdc00 + ((c - 0x10000) & 0x3ff));
        count = 2;
    }
    for (uint32_t i = 0; i < count; ++i) {
        out->appendAscii("\\u");
        appendHex(out, units[i], 4);
    }
}

// RegExp.escape (ecma262/#sec-regexp.escape): the string, escaped so that a pattern matches it literally. A leading
// digit or ASCII letter is escaped too, which keeps it from joining an escape or a backreference before it.
bool regExpEscape(JsCallInfo* call) {
    const JsString* string = jsStringOf(jsArg(call, 0));
    if (string == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "RegExp.escape takes a string");
    JsStringBuilder out{};
    for (uint32_t at = 0; at < string->length;) {
        uint32_t units = 1;
        uint32_t c = jsStringCodePointAt(string, at, &units);
        if (at == 0 && c < 0x80 && (prAsciiIsDigit(char(c)) || prAsciiIsLetter(char(c)))) {
            out.appendAscii("\\x");
            appendHex(&out, c, 2);
        } else {
            encodeForRegExpEscape(&out, c);
        }
        at += units;
    }
    return out.finish(call->realm, &call->result);
}

// RegExp.prototype.exec (ecma262/#sec-regexp.prototype.exec).
bool regExpExec(JsCallInfo* call) {
    JsInternalObject* regexp = nullptr;
    JsString* string = nullptr;
    if (!thisRegExp(call, &regexp) || !jsToString(call->realm, jsArg(call, 0), &string))
        return false;
    Match match = {};
    bool matched = false;
    bool ok = execute(call->realm, regexp, string, &match, &matched);
    if (ok)
        call->result = matched ? jsCellValue(matchArray(call->realm, regexp, string, match)) : kJsNull;
    match.groups.reset();
    return ok;
}

// RegExp.prototype.test (ecma262/#sec-regexp.prototype.test).
bool regExpTest(JsCallInfo* call) {
    JsInternalObject* regexp = nullptr;
    JsString* string = nullptr;
    if (!thisRegExp(call, &regexp) || !jsToString(call->realm, jsArg(call, 0), &string))
        return false;
    Match match = {};
    bool matched = false;
    bool ok = execute(call->realm, regexp, string, &match, &matched);
    match.groups.reset();
    return ok && result(call, jsBool(matched));
}

// RegExp.prototype.toString (ecma262/#sec-regexp.prototype.tostring).
bool regExpToString(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    if (jsObjectOf(call->receiver) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "RegExp.prototype.toString's receiver is not an object");
    PrJsValue source = kJsUndefined;
    PrJsValue flags = kJsUndefined;
    JsString* sourceString = nullptr;
    JsString* flagsString = nullptr;
    if (!jsGetNamed(realm, call->receiver, "source", &source) || !jsToString(realm, source, &sourceString) ||
            !jsGetNamed(realm, call->receiver, "flags", &flags) || !jsToString(realm, flags, &flagsString))
        return false;
    JsString* joined = jsStringConcat(call->realm, jsStringAffix(heap, "/", sourceString, "/"), flagsString);
    return joined != nullptr && result(call, jsCellValue(joined));
}

// The getters of the flags, as get RegExp.prototype.global (ecma262/#sec-get-regexp.prototype.global) is, by the magic:
// the flag's bit. RegExp.prototype (ecma262/#sec-regexp.prototype) itself has none of them.
bool regExpFlag(JsCallInfo* call) {
    JsInternalObject* regexp = regExpOf(call->receiver);
    if (regexp == nullptr) {
        if (jsObjectOf(call->receiver) == call->realm->regExpPrototype)
            return result(call, kJsUndefined);
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a RegExp");
    }
    return result(call, jsBool((regexp->magic & call->callee->magic) != 0));
}

// get RegExp.prototype.source (ecma262/#sec-get-regexp.prototype.source). EscapeRegExpPattern
// (ecma262/#sec-escaperegexppattern): a pattern as the source of a literal, with each / outside a class escaped and
// each line terminator written as its escape.
bool regExpSource(JsCallInfo* call) {
    JsHeap* heap = call->heap;
    JsInternalObject* regexp = regExpOf(call->receiver);
    if (regexp == nullptr) {
        if (jsObjectOf(call->receiver) == call->realm->regExpPrototype)
            return result(call, jsCellValue(text(heap, "(?:)")));
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a RegExp");
    }
    const JsString* source = jsStringOf(regexp->primitive);
    if (source->length == 0)
        return result(call, jsCellValue(text(heap, "(?:)")));
    JsStringBuilder out{};
    PrStringView text = jsStringView(source);
    bool inClass = false;
    // A line terminator, alone or escaped, is written as its escape, which matches it as it does.
    auto terminatorEscape = [](uint32_t c) -> const char* {
        return c == '\n' ? "\\n" : c == '\r' ? "\\r" : c == 0x2028 ? "\\u2028" : c == 0x2029 ? "\\u2029" : nullptr;
    };
    for (size_t i = 0; i < text.size;) {
        uint32_t c = 0;
        uint32_t size = prWtf8Decode(text, i, &c);
        if (const char* escape = terminatorEscape(c)) {
            out.appendAscii(escape);
            i += size;
            continue;
        }
        if (c == '\\' && i + 1 < text.size) {
            i += size;
            size = prWtf8Decode(text, i, &c);
            i += size;
            if (const char* escape = terminatorEscape(c)) {
                out.appendAscii(escape);
                continue;
            }
            out.appendAscii("\\");
            out.appendCodePoint(c);
            continue;
        }
        if (c == '[')
            inClass = true;
        else if (c == ']')
            inClass = false;
        else if (c == '/' && !inClass)
            out.appendAscii("\\");
        out.appendCodePoint(c);
        i += size;
    }
    return out.finish(call->realm, &call->result);
}

// get RegExp.prototype.flags (ecma262/#sec-get-regexp.prototype.flags). The flags getter: the letters of the flags that
// the receiver's getters report, in order.
bool regExpFlags(JsCallInfo* call) {
    if (jsObjectOf(call->receiver) == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not an object");
    char letters[8];
    size_t count = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        PrJsValue value = kJsUndefined;
        if (!jsGet(call->realm, call->receiver, jsKeyName(call->heap->nameRegExpFlags[i]), &value))
            return false;
        if (jsToBoolean(value))
            letters[count++] = kFlagLetters[i];
    }
    return result(call, jsCellValue(text(call->heap, {letters, count})));
}

// Defines an accessor of `fn` with `magic`, and of `setter` too unless it is null.
void getter(JsRealm* realm, JsObject* target, PrStringView name, JsNativeFn fn, uint32_t magic,
        JsNativeFn PR_NULLABLE setter = nullptr) {
    JsHeap* heap = realm->heap;
    JsAccessor* accessor = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    PrRawString label = prRawStringCopy("get ");
    prRawStringAppend(&label, name);
    accessor->getter = jsCellValue(jsNativeCreate(realm, prRawStringView(&label), 0, fn, magic));
    if (setter != nullptr) {
        prRawStringReset(&label);
        label = prRawStringCopy("set ");
        prRawStringAppend(&label, name);
        accessor->setter = jsCellValue(jsNativeCreate(realm, prRawStringView(&label), 1, setter));
    }
    prRawStringReset(&label);
    jsDefineNamed(realm, target, name, jsCellValue(accessor), JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
}

void method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn, uint32_t magic = 0) {
    jsDefineNamed(realm, target, name, jsCellValue(jsNativeCreate(realm, name, length, fn, magic)),
        JsPropertyFlag_Hidden);
}

} // namespace

void jsRegExpHeapInit(JsHeap* heap) {
    heap->nameLastIndex = jsNameFromText(heap, "lastIndex");
    heap->nameExec = jsNameFromText(heap, "exec");
    heap->nameFlags = jsNameFromText(heap, "flags");
    heap->nameIndex = jsNameFromText(heap, "index");
    heap->nameGroups = jsNameFromText(heap, "groups");
    for (uint32_t i = 0; i < 8; ++i)
        heap->nameRegExpFlags[i] = jsNameFromText(heap, kFlagNames[i]);
}

bool jsRegExpParseFlags(PrStringView letters, JsRegExpFlags* out) {
    JsRegExpFlags flags = 0;
    for (size_t i = 0; i < letters.size; ++i) {
        JsRegExpFlags bit = 0;
        for (uint32_t k = 0; k < 8; ++k) {
            if (letters.data[i] == kFlagLetters[k])
                bit = kFlagBits[k];
        }
        if (bit == 0 || (flags & bit) != 0)
            return false;
        flags |= bit;
    }
    if ((flags & JsRegExpFlag_Unicode) != 0 && (flags & JsRegExpFlag_UnicodeSets) != 0)
        return false;
    *out = flags;
    return true;
}

PrStatus jsRegExpCompile(PrStringView pattern, JsRegExpFlags flags, PrRegex* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrRegexOptions options = {.syntax = PrRegexSyntax_EcmaScript};
    if ((flags & JsRegExpFlag_IgnoreCase) != 0)
        options.flags |= PrRegexFlag_IgnoreCase;
    if ((flags & JsRegExpFlag_Multiline) != 0)
        options.flags |= PrRegexFlag_Multiline;
    if ((flags & JsRegExpFlag_DotAll) != 0)
        options.flags |= PrRegexFlag_DotAll;
    if ((flags & JsRegExpFlag_Unicode) != 0)
        options.flags |= PrRegexFlag_Unicode;
    if ((flags & JsRegExpFlag_UnicodeSets) != 0)
        options.flags |= PrRegexFlag_UnicodeSets;
    return prRegexCreate(pattern, &options, out);
}

bool jsIsRegExp(JsRealm* realm, PrJsValue value, bool* out) {
    *out = false;
    if (jsObjectOf(value) == nullptr)
        return true;
    PrJsValue matcher = kJsUndefined;
    if (!jsGet(realm, value, jsWellKnownKey(realm->heap, JsWellKnown_Match), &matcher))
        return false;
    *out = jsIsUndefined(matcher) ? regExpOf(value) != nullptr : jsToBoolean(matcher);
    return true;
}

bool jsRegExpCreate(JsRealm* realm, JsString* pattern, JsRegExpFlags flags, JsInternalObject* PR_NULLABLE* PR_NONNULL out) {
    PrStringView source = jsStringView(pattern);
    PrRegex* regex = nullptr;
    PrStatus status = jsRegExpCompile(source, flags, &regex);
    if (status == PrStatus_NotSupported)
        return jsThrow(realm, PrJsErrorKind_SyntaxError, "the regular expression uses what the engine does not read");
    if (status != PrStatus_Ok)
        return jsThrow(realm, PrJsErrorKind_SyntaxError, "invalid regular expression");
    *out = jsRegExpMake(realm, pattern, flags, regex);
    return true;
}

JsInternalObject* jsRegExpMake(JsRealm* realm, JsString* pattern, JsRegExpFlags flags, PrRegex* regex) {
    JsHeap* heap = realm->heap;
    JsInternalObject* regexp = jsObjectCreateAs<JsInternalObject>(heap, realm->regExpPrototype, JsObjectClass_RegExp);
    regexp->regex = regex;
    regexp->primitive = jsCellValue(pattern);
    regexp->magic = flags | kRegExpLegacy;
    regexp->realm = realm;
    jsDefineOwn(heap, regexp, lastIndexKey(heap), jsNumber(0), JsPropertyFlag_Writable);
    return regexp;
}

void jsRegExpInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    realm->regExpPrototype = prototype;
    JsObject* constructor = jsNativeCreate(realm, "RegExp", 2, regExpConstruct);
    constructor->isConstructor = true;
    realm->regExpConstructor = constructor;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, "RegExp", jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineSpecies(realm, constructor);
    method(realm, constructor, "escape", 1, regExpEscape);
    // The legacy static properties, each under its name and its alias, which start empty strings.
    struct Static {
        PrStringView name;
        PrStringView alias;
        uint32_t which;
    };
    const Static statics[] = {
        {"input", "$_", RegExpStatic_Input}, {"lastMatch", "$&", RegExpStatic_LastMatch},
        {"lastParen", "$+", RegExpStatic_LastParen}, {"leftContext", "$`", RegExpStatic_LeftContext},
        {"rightContext", "$'", RegExpStatic_RightContext},
    };
    for (const Static& st : statics) {
        JsNativeFn setter = st.which == RegExpStatic_Input ? regExpSetInput : nullptr;
        getter(realm, constructor, st.name, regExpStatic, st.which, setter);
        getter(realm, constructor, st.alias, regExpStatic, st.which, setter);
    }
    for (uint32_t i = 1; i <= 9; ++i) {
        char name[2] = {'$', char('0' + i)};
        getter(realm, constructor, {name, 2}, regExpStatic, RegExpStatic_Paren1 + i - 1);
    }
    realm->regExpLegacy.input = jsCellValue(text(heap, ""));
    realm->regExpLegacy.subject = jsCellValue(text(heap, ""));
    for (PrRegexGroup& group : realm->regExpLegacy.groups)
        group = {kPrRegexGroupNone, kPrRegexGroupNone};
    realm->regExpLegacy.lastParen = {kPrRegexGroupNone, kPrRegexGroupNone};
    method(realm, prototype, "compile", 2, regExpCompile);
    method(realm, prototype, "exec", 1, regExpExec);
    method(realm, prototype, "test", 1, regExpTest);
    method(realm, prototype, "toString", 0, regExpToString);
    getter(realm, prototype, "source", regExpSource, 0);
    getter(realm, prototype, "flags", regExpFlags, 0);
    for (uint32_t i = 0; i < 8; ++i)
        getter(realm, prototype, kFlagNames[i], regExpFlag, kFlagBits[i]);

    struct SymbolMethod {
        JsWellKnown symbol;
        PrStringView name;
        uint32_t length;
        JsNativeFn fn;
    };
    const SymbolMethod symbolMethods[] = {
        {JsWellKnown_Match, "[Symbol.match]", 1, regExpSymbolMatch},
        {JsWellKnown_MatchAll, "[Symbol.matchAll]", 1, regExpSymbolMatchAll},
        {JsWellKnown_Replace, "[Symbol.replace]", 2, regExpSymbolReplace},
        {JsWellKnown_Search, "[Symbol.search]", 1, regExpSymbolSearch},
        {JsWellKnown_Split, "[Symbol.split]", 2, regExpSymbolSplit},
    };
    for (const SymbolMethod& m : symbolMethods)
        jsDefineOwn(heap, prototype, jsWellKnownKey(heap, m.symbol),
            jsCellValue(jsNativeCreate(realm, m.name, m.length, m.fn)), JsPropertyFlag_Hidden);

    JsObject* iterators = jsObjectCreate(heap, realm->iteratorPrototype, JsObjectClass_Plain);
    realm->regExpStringIteratorPrototype = iterators;
    method(realm, iterators, "next", 0, regExpStringIteratorNext);
    jsDefineOwn(heap, iterators, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(text(heap, "RegExp String Iterator")), JsPropertyFlag_Configurable);

    JsObject* sp = realm->stringPrototype;
    method(realm, sp, "match", 1, stringMatch);
    method(realm, sp, "matchAll", 1, stringMatchAll);
    method(realm, sp, "replace", 2, stringReplace, 0);
    method(realm, sp, "replaceAll", 2, stringReplace, 1);
    method(realm, sp, "search", 1, stringSearch);
    method(realm, sp, "split", 2, stringSplit);
}

} // namespace pr_impl
