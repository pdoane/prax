// The console namespace in lib/js (html_console_js.h). Each method's function has the realm's console state as its
// context.

#include "html/js/src/html_console_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/text_buffer.h"
#include "pr/time.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A label and its count, or the time on the realm's clock at which its timer started.
template <typename T>
struct HtmlJsLabeled {
    PrRawString label;
    T value;
};

struct HtmlJsConsole {
    PrJsRealm* realm;
    HtmlJsConsolePrinter printer;
    RawArray<HtmlJsLabeled<double>> counts;
    RawArray<HtmlJsLabeled<PrClockTime>> timers;
    uint32_t depth;
};

namespace {

template <typename T>
void resetLabeled(RawArray<HtmlJsLabeled<T>>* list) {
    for (uint32_t i = 0; i < list->count; ++i)
        prRawStringReset(&list->data[i].label);
    list->reset();
}

template <typename T>
HtmlJsLabeled<T>* PR_NULLABLE findLabel(RawArray<HtmlJsLabeled<T>>* list, PrStringView label) {
    for (uint32_t i = 0; i < list->count; ++i) {
        if (prRawStringView(&list->data[i].label) == label)
            return &list->data[i];
    }
    return nullptr;
}

HtmlJsConsole* consoleOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsConsole*>(context);
}

// Appends the value as console/#generic-javascript-object-formatting formats it: the value's string, a symbol's as
// Symbol(description), or [object] for a value whose conversion throws, which is not reported.
void appendValue(PrJsRealm* realm, PrTextBuffer* out, PrJsValue value) {
    PrStringView text = {};
    if (prJsValueIsSymbol(value)) {
        PrJsValue description = prJsUndefined();
        prTextBufferAppend(out, "Symbol(");
        if (prJsValueProperty(realm, value, "description", &description) && prJsValueIsString(description) &&
                prJsValueToString(realm, description, &text))
            prTextBufferAppend(out, text);
        prTextBufferAppendChar(out, ')');
    } else if (prJsValueToString(realm, value, &text)) {
        prTextBufferAppend(out, text);
    } else {
        prJsExceptionTake(prJsRealmHeap(realm));
        prTextBufferAppend(out, "[object]");
    }
}

// Calls a global function on one argument, as the formatter's %d and %f call %parseInt% and %parseFloat%. Returns NaN
// for a symbol, and for a call that throws, which is not reported.
double parsed(PrJsRealm* realm, PrStringView function, PrJsValue value) {
    if (prJsValueIsSymbol(value))
        return kPrF64Nan;
    PrJsValue parse = prJsUndefined();
    PrJsValue result = prJsUndefined();
    double number = kPrF64Nan;
    if (!prJsValueProperty(realm, prJsObjectValue(prJsRealmGlobal(realm)), function, &parse) ||
            !prJsCall(realm, parse, prJsUndefined(), &value, 1, &result) || !prJsValueToNumber(realm, result, &number)) {
        prJsExceptionTake(prJsRealmHeap(realm));
        return kPrF64Nan;
    }
    return number;
}

void appendNumber(PrJsRealm* realm, PrTextBuffer* out, double number) {
    appendValue(realm, out, prJsNumber(number));
}

// The `count` arguments of a call from `first`, which a method logs.
struct Arguments {
    PrJsCall* call;
    uint32_t first;
    uint32_t count;

    PrJsValue at(uint32_t index) const {
        return prJsCallArg(call, first + index);
    }
};

// Runs console/#formatter over the arguments, writing into `out`. Returns the number of arguments that it consumed.
uint32_t format(PrJsRealm* realm, PrTextBuffer* out, const Arguments& args) {
    PrStringView text = {};
    if (!prJsValueToString(realm, args.at(0), &text)) {
        prJsExceptionTake(prJsRealmHeap(realm));
        return 0;
    }
    uint32_t used = 1;
    for (size_t i = 0; i < text.size; ++i) {
        char specifier = i + 1 < text.size && text.data[i] == '%' ? text.data[i + 1] : 0;
        bool known = specifier == 's' || specifier == 'd' || specifier == 'i' || specifier == 'f' ||
            specifier == 'o' || specifier == 'O' || specifier == 'c';
        if (!known || used == args.count) {
            prTextBufferAppendChar(out, text.data[i]);
            continue;
        }
        PrJsValue current = args.at(used++);
        switch (specifier) {
            case 'd':
            case 'i':
                appendNumber(realm, out, parsed(realm, "parseInt", current));
                break;
            case 'f':
                appendNumber(realm, out, parsed(realm, "parseFloat", current));
                break;
            case 'c':
                break;
            default:
                appendValue(realm, out, current);
                break;
        }
        ++i;
    }
    return used;
}

void print(HtmlJsConsole* console, PrHtmlJsConsoleLevel level, PrStringView text) {
    if (console->printer.print != nullptr)
        console->printer.print(console->printer.context, console->realm, level, console->depth, text);
}

// console/#logger, after the `prefix` that a method gives its message.
void logger(HtmlJsConsole* console, PrHtmlJsConsoleLevel level, PrStringView prefix, const Arguments& args) {
    if (args.count == 0 && prefix.size == 0)
        return;
    PrTextBuffer out = {};
    prTextBufferAppend(&out, prefix);
    uint32_t used = 0;
    if (args.count > 1 && prJsValueIsString(args.at(0))) {
        if (prefix.size != 0)
            prTextBufferAppendChar(&out, ' ');
        used = format(console->realm, &out, args);
    }
    for (uint32_t i = used; i < args.count; ++i) {
        if (i != 0 || prefix.size != 0)
            prTextBufferAppendChar(&out, ' ');
        appendValue(console->realm, &out, args.at(i));
    }
    print(console, level, prTextBufferView(&out));
    prTextBufferReset(&out);
}

Arguments argumentsOf(PrJsCall* call, uint32_t first) {
    uint32_t count = prJsCallArgCount(call);
    return {.call = call, .first = first, .count = count > first ? count - first : 0};
}

// The logging methods other than assert, each at its level (console/#logging), by `Level`. trace prefixes its message,
// and dir and table print their one argument, not a format.
template <PrHtmlJsConsoleLevel Level, bool Single = false, bool Trace = false>
bool logMethod(void* PR_NULLABLE context, PrJsCall* call) {
    Arguments args = argumentsOf(call, 0);
    if (Single && args.count > 1)
        args.count = 1;
    logger(consoleOf(context), Level, Trace ? "Trace:" : PrStringView{}, args);
    return true;
}

// console/#assert
bool assertMethod(void* PR_NULLABLE context, PrJsCall* call) {
    if (prJsValueToBoolean(prJsCallArg(call, 0)))
        return true;
    Arguments args = argumentsOf(call, 1);
    logger(consoleOf(context), PrHtmlJsConsoleLevel_Error, "Assertion failed:", args);
    return true;
}

// console/#clear
bool clearMethod(void* PR_NULLABLE context, PrJsCall* call) {
    (void)call;
    consoleOf(context)->depth = 0;
    return true;
}

// The label argument, which is "default" where it is not given.
bool labelOf(PrJsCall* call, PrStringView* out) {
    *out = "default";
    PrJsValue value = prJsCallArg(call, 0);
    return prJsValueIsUndefined(value) || prJsValueToString(prJsCallRealm(call), value, out);
}

// console/#count and console/#countreset, by `Reset`.
template <bool Reset>
bool countMethod(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsConsole* console = consoleOf(context);
    PrStringView label = {};
    if (!labelOf(call, &label))
        return false;
    HtmlJsLabeled<double>* found = findLabel(&console->counts, label);
    PrTextBuffer text = {};
    prTextBufferAppend(&text, label);
    if (!Reset) {
        if (found == nullptr) {
            found = &console->counts.emplace();
            *found = {.label = prRawStringCopy(label), .value = 0};
        }
        found->value += 1;
        prTextBufferAppend(&text, ": ");
        appendNumber(console->realm, &text, found->value);
        print(console, PrHtmlJsConsoleLevel_Info, prTextBufferView(&text));
    } else if (found != nullptr) {
        found->value = 0;
    } else {
        prTextBufferAppend(&text, ": no count to reset");
        print(console, PrHtmlJsConsoleLevel_Warn, prTextBufferView(&text));
    }
    prTextBufferReset(&text);
    return true;
}

// console/#group and console/#groupcollapsed, which print their arguments and then indent, and console/#groupend.
bool groupMethod(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsConsole* console = consoleOf(context);
    Arguments args = argumentsOf(call, 0);
    if (args.count != 0)
        logger(console, PrHtmlJsConsoleLevel_Log, PrStringView{}, args);
    ++console->depth;
    return true;
}

bool groupEndMethod(void* PR_NULLABLE context, PrJsCall* call) {
    (void)call;
    HtmlJsConsole* console = consoleOf(context);
    if (console->depth != 0)
        --console->depth;
    return true;
}

// The steps of the timer methods.
enum {
    TimerStep_Start,    // console/#time
    TimerStep_Log,      // console/#timelog
    TimerStep_End,      // console/#timeend
};
typedef uint8_t TimerStep;

template <TimerStep Step>
bool timeMethod(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsConsole* console = consoleOf(context);
    PrStringView label = {};
    if (!labelOf(call, &label))
        return false;
    HtmlJsLabeled<PrClockTime>* found = findLabel(&console->timers, label);
    PrTextBuffer text = {};
    prTextBufferAppend(&text, label);
    if (Step == TimerStep_Start && found == nullptr) {
        PrClockTime now = prClockNow(prJsRealmClock(console->realm));
        console->timers.push({.label = prRawStringCopy(label), .value = now});
    } else if (Step == TimerStep_Start || found == nullptr) {
        prTextBufferAppend(&text, Step == TimerStep_Start ? ": timer already exists" : ": no such timer");
        print(console, PrHtmlJsConsoleLevel_Warn, prTextBufferView(&text));
    } else {
        prTextBufferAppend(&text, ": ");
        appendNumber(console->realm, &text, prClockElapsed(prJsRealmClock(console->realm), found->value));
        prTextBufferAppend(&text, " ms");
        if (Step == TimerStep_End) {
            prRawStringReset(&found->label);
            console->timers.erase(uint32_t(found - console->timers.data));
        }
        Arguments args = argumentsOf(call, 1);
        if (Step != TimerStep_Log)
            args.count = 0;
        logger(console, PrHtmlJsConsoleLevel_Info, prTextBufferView(&text), args);
    }
    prTextBufferReset(&text);
    return true;
}

// The namespace's operations, none of which requires an argument.
struct ConsoleMethod {
    PrStringView name;
    PrJsNativeFn fn;
};

constexpr ConsoleMethod kMethods[] = {
    {"assert", assertMethod},
    {"clear", clearMethod},
    {"debug", logMethod<PrHtmlJsConsoleLevel_Debug>},
    {"error", logMethod<PrHtmlJsConsoleLevel_Error>},
    {"info", logMethod<PrHtmlJsConsoleLevel_Info>},
    {"log", logMethod<PrHtmlJsConsoleLevel_Log>},
    {"table", logMethod<PrHtmlJsConsoleLevel_Log, true>},
    {"trace", logMethod<PrHtmlJsConsoleLevel_Log, false, true>},
    {"warn", logMethod<PrHtmlJsConsoleLevel_Warn>},
    {"dir", logMethod<PrHtmlJsConsoleLevel_Log, true>},
    {"dirxml", logMethod<PrHtmlJsConsoleLevel_Log>},
    {"count", countMethod<false>},
    {"countReset", countMethod<true>},
    {"group", groupMethod},
    {"groupCollapsed", groupMethod},
    {"groupEnd", groupEndMethod},
    {"time", timeMethod<TimerStep_Start>},
    {"timeLog", timeMethod<TimerStep_Log>},
    {"timeEnd", timeMethod<TimerStep_End>},
};

} // namespace

HtmlJsConsole* htmlJsConsoleDefine(PrJsRealm* realm, HtmlJsConsolePrinter printer) {
    HtmlJsConsole* console = allocZeroed<HtmlJsConsole>();
    console->realm = realm;
    console->printer = printer;
    PrJsHeap* heap = prJsRealmHeap(realm);
    uint32_t scope = prJsScopeBegin(heap);
    // webidl/#namespace-object: its prototype is an object whose prototype is %Object.prototype%.
    PrJsObject* prototype = prJsObjectCreateInheriting(heap, prJsRealmObjectPrototype(realm));
    PrJsObject* object = prJsObjectCreateInheriting(heap, prototype);
    for (const ConsoleMethod& method : kMethods) {
        PrJsObject* function = prJsObjectCreateFunction(realm, method.name, 0, method.fn, console);
        prJsObjectDefine(heap, object, method.name, prJsObjectValue(function), PrJsAttribute_All);
    }
    prJsObjectDefineSymbol(heap, object, PrJsWellKnownSymbol_ToStringTag, prJsString(heap, "console"),
        PrJsAttribute_Configurable);
    prJsObjectDefine(heap, prJsRealmGlobal(realm), "console", prJsObjectValue(object),
        PrJsAttribute_Writable | PrJsAttribute_Configurable);
    prJsScopeEnd(heap, scope);
    return console;
}

void htmlJsConsoleDestroy(HtmlJsConsole* PR_NULLABLE console) {
    if (console == nullptr)
        return;
    resetLabeled(&console->counts);
    resetLabeled(&console->timers);
    prMemoryFree(console);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
