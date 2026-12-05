// The parser: a lexer over WTF-8 source, and a recursive descent parser that builds the tree.
//
// ecma262 - https://tc39.es/ecma262/

#include "js/src/js_parser.h"

#include "pr/count_of.h"
#include "pr/float_convert.h"
#include "pr/regex.h"
#include "pr/text_buffer.h"
#include "pr/unicode.h"
#include "pr/utf8.h"

#include "js/src/js_bigint.h"
#include "js/src/js_regexp.h"

namespace pr_impl {

namespace {

// The precedence of each binary operator, from the lowest; 0 for a token that is no binary operator.
uint32_t precedence(JsToken token, bool allowIn) {
    switch (token) {
        case JsToken_QuestionQuestion:
            return 1;
        case JsToken_BarBar:
            return 2;
        case JsToken_AmpersandAmpersand:
            return 3;
        case JsToken_Bar:
            return 4;
        case JsToken_Caret:
            return 5;
        case JsToken_Ampersand:
            return 6;
        case JsToken_Equal:
        case JsToken_NotEqual:
        case JsToken_StrictEqual:
        case JsToken_StrictNotEqual:
            return 7;
        case JsToken_Less:
        case JsToken_Greater:
        case JsToken_LessEqual:
        case JsToken_GreaterEqual:
        case JsToken_Instanceof:
            return 8;
        case JsToken_In:
            return allowIn ? 8 : 0;
        case JsToken_ShiftLeft:
        case JsToken_ShiftRight:
        case JsToken_ShiftRightUnsigned:
            return 9;
        case JsToken_Plus:
        case JsToken_Minus:
            return 10;
        case JsToken_Star:
        case JsToken_Slash:
        case JsToken_Percent:
            return 11;
        case JsToken_StarStar:
            return 12;
        default:
            return 0;
    }
}

bool isAssignment(JsToken token) {
    return token >= JsToken_Assign && token <= JsToken_QuestionQuestionAssign;
}

// Returns true if a token goes on with an expression that a primary expression began, so that no semicolon is inserted
// before it on a new line (ecma262/#sec-rules-of-automatic-semicolon-insertion): an operator, a member access, a call,
// a template, a conditional or a comma. ++ and -- on a new line begin the next statement instead.
bool continuesExpression(JsToken token) {
    switch (token) {
        case JsToken_Dot:
        case JsToken_QuestionDot:
        case JsToken_LeftBracket:
        case JsToken_LeftParen:
        case JsToken_Template:
        case JsToken_Question:
        case JsToken_Comma:
            return true;
        default:
            return precedence(token, true) != 0 || isAssignment(token);
    }
}

// Returns true if a line terminator starts at `at` in WTF-8 `source`: LF, CR, LS or PS (LineTerminator).
bool isLineTerminatorAt(PrStringView source, size_t at) {
    uint8_t c = uint8_t(source.data[at]);
    if (c == '\n' || c == '\r')
        return true;
    return c == 0xe2 && at + 2 < source.size && uint8_t(source.data[at + 1]) == 0x80 &&
        (uint8_t(source.data[at + 2]) == 0xa8 || uint8_t(source.data[at + 2]) == 0xa9);
}

// The code points that may begin and continue a name: ID_Start and ID_Continue, with $ and _, and the joiners.
bool isIdentifierStart(uint32_t c) {
    if (c < 0x80)
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '$';
    return (prUnicodeFlags(c) & PrUnicodeFlag_IdStart) != 0;
}

bool isIdentifierPart(uint32_t c) {
    if (c < 0x80)
        return isIdentifierStart(c) || (c >= '0' && c <= '9');
    return c == 0x200c || c == 0x200d || (prUnicodeFlags(c) & PrUnicodeFlag_IdContinue) != 0;
}

// The words that cannot name a binding.
constexpr PrStringView kReserved[] = {
    "break", "case", "catch", "class", "const", "continue", "debugger", "default", "delete", "do", "else", "enum",
    "export", "extends", "false", "finally", "for", "function", "if", "import", "in", "instanceof", "new", "null",
    "return", "super", "switch", "this", "throw", "true", "try", "typeof", "var", "void", "while", "with",
};

// The words that cannot name a binding or be a reference in strict code.
constexpr PrStringView kStrictReserved[] = {
    "implements", "interface", "let", "package", "private", "protected", "public", "static", "yield",
};

bool isWordIn(PrStringView text, const PrStringView* words, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        if (text == words[i])
            return true;
    }
    return false;
}

// The lexer's position, which a speculative scan saves and restores.
struct LexerState {
    size_t at;
    uint32_t line;
    JsToken token;
    bool newlineBefore;
    size_t tokenStart;
    size_t tokenEnd;
    size_t previousEnd;         // the end of the token before
    double number;
    uint32_t string;
    uint16_t op;
    bool escaped;           // the name was written with an escape, so it is no keyword, and its name is `name`
    bool legacyEscape;      // the string has a legacy octal or non-octal decimal escape, which strict code forbids
    uint32_t name;
    uint32_t raw;           // a template part's raw string: its source text, each line ending an LF
};

// Returns true for a using or an await using declaration.
bool isUsing(JsDeclaration declaration) {
    return declaration == JsDeclaration_Using || declaration == JsDeclaration_AwaitUsing;
}

// The error of code that nests past what the native stack holds (jsStackPassed), as a call's that recurses that deep.
constexpr PrStringView kTooDeep = "Maximum call stack size exceeded";

struct Parser {
    JsHeap* heap;
    PrStringView source;
    JsTree* tree;
    JsSourceError* error;
    bool failed;
    LexerState lex;
    bool strict;
    uint32_t functionDepth;
    bool module;                      // the goal is a module, whose await is reserved everywhere
    bool parameterText;               // the text is a Function constructor's parameters, which no line begins
    bool topLevelAwait;               // a module's top level awaits
    JsHashTable exportedNames;        // the names that the module exports, each once, plus one
    RawArray<uint32_t> labels;        // the labels around the statement, from labelBase in its function
    JsHashTable arrows;               // by a parenthesis's offset plus one: 1 for an arrow's, 2 for none (arrowAhead)
    uint32_t labelBase;
    uint32_t staticBlockDepth;  // the functionDepth of the innermost class static block's body, which no return leaves
    uint32_t statementDepth;    // the statements that hold the one being parsed, and it
    uint32_t caseDepth;         // the statementDepth of a switch's case clause's statements, which no using may be
    size_t spanOffset;          // where the text that is read starts in the tree's source

    // What the innermost function that is not an arrow lets its code reach: super's properties in a method, super() in
    // a derived constructor, new.target in any function, no arguments in a class's field initializer, no await as a
    // name in a class's static block, and yield as an expression, not a name, in a generator.
    struct FunctionContext {
        bool superProperty;
        bool superCall;
        bool newTarget;
        bool fieldInitializer;
        bool awaitReserved;
        bool generator;
        bool async;             // await is an expression, not a name
        bool parameters;        // the function's parameters, where its yield and await are no expressions
    };
    FunctionContext context;

    // A class body's private names, and the references in it, which a class around it may declare instead.
    struct PrivateDeclaration {
        uint32_t name;
        uint8_t kind;           // a JsPropertyKind: a field, a method, a getter or a setter
        bool isStatic;
        bool paired;            // a getter or a setter that a later declaration of the name pairs
    };
    struct PrivateReference {
        uint32_t name;
        uint32_t line;
    };
    struct PrivateScope {
        RawArray<PrivateDeclaration> declared;
        JsHashTable names;   // a declared name plus one to its first declaration
        RawArray<PrivateReference> references;
    };
    RawArray<PrivateScope> privateScopes;

    // Notes a reference to a private name, which the innermost class must declare, or one around it.
    bool referencePrivate(uint32_t name) {
        if (privateScopes.count == 0)
            return fail("a private name outside a class");
        privateScopes.last().references.push({name, lex.line});
        return true;
    }

    // Declares a private name of the innermost class, which only a getter and a setter may share.
    bool declarePrivate(uint32_t name, uint8_t kind, bool isStatic) {
        if (name == jsNameFromText(heap, "#constructor"))
            return fail("a private name cannot be #constructor");
        PrivateScope& scope = privateScopes.last();
        uint32_t found = scope.names.find(uintptr_t(name) + 1);
        if (found != kArrayMissing) {
            // A name's second declaration pairs a getter and a setter, and a third has nothing to pair.
            PrivateDeclaration& other = scope.declared.data[scope.names.values.data[found]];
            bool pair = (kind == JsPropertyKind_Getter && other.kind == JsPropertyKind_Setter) ||
                (kind == JsPropertyKind_Setter && other.kind == JsPropertyKind_Getter);
            if (!pair || other.paired || other.isStatic != isStatic)
                return fail("a private name is declared twice");
            other.paired = true;
        } else {
            *scope.names.findOrInsert(uintptr_t(name) + 1, 0) = scope.declared.count;
        }
        scope.declared.push({name, kind, isStatic, false});
        return true;
    }

    // Ends a class body: its references that it does not declare go to the class around it, or fail.
    bool endPrivateScope() {
        PrivateScope scope = privateScopes.last();
        privateScopes.pop();
        bool ok = true;
        for (uint32_t i = 0; i < scope.references.count && ok; ++i) {
            const PrivateReference& reference = scope.references.data[i];
            if (scope.names.find(uintptr_t(reference.name) + 1) != kArrayMissing)
                continue;
            if (privateScopes.count != 0)
                privateScopes.last().references.push(reference);
            else
                ok = fail("a private name that no class declares");
        }
        scope.declared.reset();
        scope.names.reset();
        scope.references.reset();
        return ok;
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Errors

    bool fail(PrStringView message, PrJsErrorKind kind = PrJsErrorKind_SyntaxError) {
        if (!failed) {
            failed = true;
            prRawStringReplace(&error->message, message);
            error->line = lex.line;
            error->kind = kind;
        }
        lex.token = JsToken_End;
        return false;
    }

    // Fails, for a parse that returns a node.
    uint32_t failNode(PrStringView message) {
        fail(message);
        return kJsNone;
    }

    // Fails where the code nests past what the native stack holds.
    uint32_t failTooDeep() {
        fail(kTooDeep, PrJsErrorKind_RangeError);
        return kJsNone;
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Lexing

    uint32_t peekChar(size_t offset = 0) const {
        size_t at = lex.at + offset;
        return at < source.size ? uint8_t(source.data[at]) : 0;
    }

    // Returns true if a numeric literal's next code point would continue it: a name's start, or a digit
    // (ecma262/#sec-literals-numeric-literals).
    bool followsNumber() const {
        if (lex.at >= source.size)
            return false;
        uint32_t size = 0;
        uint32_t next = codePoint(lex.at, &size);
        return isIdentifierStart(next) || (next >= '0' && next <= '9');
    }

    // Reads the code point at `at`, and its size.
    uint32_t codePoint(size_t at, uint32_t* size) const {
        uint32_t value = 0;
        *size = prWtf8Decode(source, at, &value);
        return value;
    }

    uint32_t addString(const JsStringBuilder& units) {
        tree->stringStarts.push(tree->text.count);
        if (units.text.size != 0)
            tree->text.append(units.text.data, units.text.size);
        return tree->stringStarts.count - 1;
    }

    uint32_t addText(PrStringView text) {
        tree->stringStarts.push(tree->text.count);
        if (text.size != 0)
            tree->text.append(text.data, uint32_t(text.size));
        return tree->stringStarts.count - 1;
    }

    // The text of a string literal.
    PrStringView stringText(uint32_t string) const {
        uint32_t start = tree->stringStarts.data[string];
        uint32_t end = string + 1 < tree->stringStarts.count ? tree->stringStarts.data[string + 1] : tree->text.count;
        return {tree->text.data + start, end - start};
    }

    // Reads a hexadecimal number of `digits` digits, as an EscapeSequence (ecma262/#prod-EscapeSequence) writes one, or
    // of any number of digits between braces if `digits` is 0.
    bool hexEscape(uint32_t digits, uint32_t* out) {
        uint32_t value = 0;
        bool braced = digits == 0;
        if (braced) {
            if (peekChar() != '{')
                return fail("malformed escape");
            ++lex.at;
        }
        uint32_t count = 0;
        while (braced ? peekChar() != '}' : count < digits) {
            uint32_t c = peekChar();
            uint32_t digit = 0;
            if (c >= '0' && c <= '9')
                digit = c - '0';
            else if (c >= 'a' && c <= 'f')
                digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F')
                digit = c - 'A' + 10;
            else
                return fail("malformed escape");
            value = value * 16 + digit;
            if (value > 0x10ffff)
                return fail("escape past the last code point");
            ++lex.at;
            ++count;
        }
        if (braced) {
            if (count == 0)
                return fail("malformed escape");
            ++lex.at;
        }
        *out = value;
        return true;
    }

    // Reads the escape after a backslash into `units`.
    bool escape(JsStringBuilder* units, bool templateLiteral) {
        uint32_t c = peekChar();
        ++lex.at;
        switch (c) {
            case 'n':
                units->appendUnit('\n');
                return true;
            case 't':
                units->appendUnit('\t');
                return true;
            case 'r':
                units->appendUnit('\r');
                return true;
            case 'b':
                units->appendUnit('\b');
                return true;
            case 'f':
                units->appendUnit('\f');
                return true;
            case 'v':
                units->appendUnit('\v');
                return true;
            case '0':
                if (peekChar() >= '0' && peekChar() <= '9') {
                    if (strict || templateLiteral)
                        return fail("octal escapes are not allowed here");
                    lex.legacyEscape = true;
                    break;
                }
                units->appendUnit(0);
                return true;
            case 'x': {
                uint32_t value = 0;
                if (!hexEscape(2, &value))
                    return false;
                units->appendUnit(uint16_t(value));
                return true;
            }
            case 'u': {
                uint32_t value = 0;
                if (!hexEscape(peekChar() == '{' ? 0 : 4, &value))
                    return false;
                units->appendCodePoint(value);
                return true;
            }
            case '\r':
                if (peekChar() == '\n')
                    ++lex.at;
                ++lex.line;
                return true;
            case '\n':
                ++lex.line;
                return true;
            default:
                break;
        }
        if (c >= '1' && c <= '9') {
            if (strict || templateLiteral || c >= '8') {
                if (c >= '8' && !strict && !templateLiteral) {
                    lex.legacyEscape = true;
                    units->appendUnit(uint16_t(c));
                    return true;
                }
                return fail("octal escapes are not allowed here");
            }
        }
        if (c >= '0' && c <= '7') {
            // A legacy octal escape of up to three digits, at most 0377.
            lex.legacyEscape = true;
            uint32_t value = c - '0';
            if (peekChar() >= '0' && peekChar() <= '7') {
                value = value * 8 + (peekChar() - '0');
                ++lex.at;
                if (c <= '3' && peekChar() >= '0' && peekChar() <= '7') {
                    value = value * 8 + (peekChar() - '0');
                    ++lex.at;
                }
            }
            units->appendUnit(uint16_t(value));
            return true;
        }
        --lex.at;
        uint32_t size = 0;
        uint32_t value = codePoint(lex.at, &size);
        lex.at += size;
        if (value == 0x2028 || value == 0x2029) {
            ++lex.line;
            return true;
        }
        units->appendCodePoint(value);
        return true;
    }

    // Reads a StringLiteral (ecma262/#prod-StringLiteral) after its opening quote.
    void readString(uint32_t quote) {
        JsStringBuilder units{};
        lex.legacyEscape = false;
        ++lex.at;
        for (;;) {
            if (lex.at >= source.size) {
                fail("unterminated string");
                break;
            }
            uint32_t c = peekChar();
            if (c == quote) {
                ++lex.at;
                break;
            }
            if (c == '\n' || c == '\r') {
                fail("unterminated string");
                break;
            }
            if (c == '\\') {
                ++lex.at;
                if (!escape(&units, false))
                    break;
                continue;
            }
            uint32_t size = 0;
            uint32_t value = codePoint(lex.at, &size);
            lex.at += size;
            // A line or paragraph separator is part of a string's value, and ends a line of the source.
            if (value == 0x2028 || value == 0x2029)
                ++lex.line;
            units.appendCodePoint(value);
        }
        lex.string = addString(units);
        lex.token = JsToken_String;
        units.reset();
    }

    // Reads a Template's (ecma262/#prod-Template) part, from after its opening backtick or the brace that closes a
    // substitution: its cooked string, which is kJsNone where an escape is malformed (NotEscapeSequence), and its raw
    // string. A tagged template's part is undefined where it has no cooked string, and any other template's is an
    // error.
    void readTemplatePart() {
        JsStringBuilder units{};
        lex.op = 0;
        size_t start = lex.at;
        size_t end = start;
        bool malformed = false;
        for (;;) {
            if (lex.at >= source.size) {
                fail("unterminated template");
                break;
            }
            uint32_t c = peekChar();
            if (c == '`') {
                end = lex.at;
                ++lex.at;
                lex.op = 1;
                break;
            }
            if (c == '$' && peekChar(1) == '{') {
                end = lex.at;
                lex.at += 2;
                break;
            }
            if (c == '\\') {
                ++lex.at;
                size_t mark = lex.at;
                uint32_t line = lex.line;
                if (!escape(&units, true)) {
                    // A malformed escape is no error yet: its character after the backslash is skipped, and what
                    // follows reads as the template's text.
                    failed = false;
                    prRawStringReset(&error->message);
                    malformed = true;
                    lex.at = mark;
                    lex.line = line;
                    if (lex.at < source.size) {
                        uint32_t size = 0;
                        codePoint(lex.at, &size);
                        lex.at += size;
                    }
                }
                continue;
            }
            if (c == '\r') {
                // A template normalizes its line endings to LF.
                ++lex.at;
                if (peekChar() == '\n')
                    ++lex.at;
                units.appendUnit('\n');
                ++lex.line;
                continue;
            }
            if (c == '\n')
                ++lex.line;
            uint32_t size = 0;
            uint32_t value = codePoint(lex.at, &size);
            lex.at += size;
            if (value == 0x2028 || value == 0x2029)
                ++lex.line;
            units.appendCodePoint(value);
        }
        lex.string = malformed ? kJsNone : addString(units);
        units.reset();
        // The raw string is the source text, with each CR LF and CR an LF.
        JsStringBuilder raw{};
        for (size_t i = start; i < end;) {
            size_t run = i;
            while (run < end && source.data[run] != '\r')
                ++run;
            raw.appendText({source.data + i, run - i});
            if (run == end)
                break;
            raw.appendUnit('\n');
            i = run + 1;
            if (i < end && source.data[i] == '\n')
                ++i;
        }
        lex.raw = addString(raw);
        raw.reset();
        lex.token = JsToken_Template;
    }

    // The value of a digit of any radix up to 16, or 16 for a character that is none.
    static uint32_t digitValue(uint32_t c) {
        if (c >= '0' && c <= '9')
            return c - '0';
        if ((c | 0x20) >= 'a' && (c | 0x20) <= 'f')
            return (c | 0x20) - 'a' + 10;
        return 16;
    }

    // Scans the digits of `radix` at the cursor, which numeric separators may join (NumericLiteralSeparator): a
    // separator stands between two digits. Returns the number of digits.
    uint32_t scanDigits(uint32_t radix) {
        uint32_t count = 0;
        for (;;) {
            uint32_t c = peekChar();
            if (c == '_') {
                if (count == 0 || digitValue(peekChar(1)) >= radix) {
                    fail("a numeric separator stands only between digits");
                    return count;
                }
                ++lex.at;
                continue;
            }
            if (digitValue(c) >= radix)
                return count;
            ++lex.at;
            ++count;
        }
    }

    // Ends a BigInt literal (ecma262/#prod-BigIntLiteralSuffix) whose digits in `radix` lie between `first` and the
    // suffix, n, at the current position.
    void readBigInt(size_t first, uint32_t radix) {
        PrTextBuffer digits = {};
        for (size_t i = first; i < lex.at; ++i) {
            if (source.data[i] != '_')
                prTextBufferAppendChar(&digits, source.data[i]);
        }
        ++lex.at;
        lex.string = addText(prTextBufferView(&digits));
        prTextBufferReset(&digits);
        lex.op = uint16_t(radix);
        if (followsNumber())
            fail("an identifier starts immediately after a number");
        lex.token = JsToken_BigInt;
    }

    // Reads a NumericLiteral (ecma262/#prod-NumericLiteral).
    void readNumber() {
        size_t start = lex.at;
        uint32_t c = peekChar();
        uint32_t next = peekChar(1) | 0x20;
        if (c == '0' && (next == 'x' || next == 'o' || next == 'b')) {
            uint32_t radix = next == 'x' ? 16 : next == 'o' ? 8 : 2;
            lex.at += 2;
            size_t first = lex.at;
            if (scanDigits(radix) == 0)
                fail("malformed number");
            if (peekChar() == 'n') {
                readBigInt(first, radix);
                return;
            }
            // The digits' value as a BigInt rounds as the whole literal does, which a running sum in a double would not
            // past 2^53.
            PrTextBuffer digits = {};
            for (size_t i = first; i < lex.at; ++i) {
                if (source.data[i] != '_')
                    prTextBufferAppendChar(&digits, source.data[i]);
            }
            lex.number = jsBigIntDigitsToNumber(prTextBufferView(&digits), radix);
            prTextBufferReset(&digits);
        } else {
            // A legacy octal literal, of octal digits after a 0, or a NonOctalDecimalIntegerLiteral
            // (ecma262/#prod-NonOctalDecimalIntegerLiteral), which has an 8 or a 9 and is a decimal literal's integer
            // part. Strict code has neither.
            bool legacy = c == '0' && peekChar(1) >= '0' && peekChar(1) <= '9';
            size_t integerEnd = lex.at + 1;
            bool octal = legacy;
            while (legacy && integerEnd < source.size && source.data[integerEnd] >= '0' && source.data[integerEnd] <= '9') {
                if (source.data[integerEnd] >= '8')
                    octal = false;
                ++integerEnd;
            }
            if (legacy && strict)
                fail("octal literals are not allowed in strict mode");
            if (octal) {
                double value = 0;
                for (size_t i = lex.at + 1; i < integerEnd; ++i)
                    value = value * 8 + (source.data[i] - '0');
                lex.at = integerEnd;
                lex.number = value;
            } else {
                // An integer part of 0 is the digit alone, which no separator follows.
                if (legacy)
                    lex.at = integerEnd;
                else if (c == '0')
                    ++lex.at;
                else
                    scanDigits(10);
                // An integer, with no fraction or exponent, may be a BigInt, which a literal that begins with 0 is not.
                if (peekChar() == 'n' && c != '.' && !legacy) {
                    readBigInt(start, 10);
                    return;
                }
                if (peekChar() == '.') {
                    ++lex.at;
                    if (peekChar() != '_')
                        scanDigits(10);
                }
                if ((peekChar() | 0x20) == 'e') {
                    ++lex.at;
                    if (peekChar() == '+' || peekChar() == '-')
                        ++lex.at;
                    if (scanDigits(10) == 0)
                        fail("malformed number");
                }
                // The value is that of the text without its separators.
                PrTextBuffer digits = {};
                for (size_t i = start; i < lex.at; ++i) {
                    if (source.data[i] != '_')
                        prTextBufferAppendChar(&digits, source.data[i]);
                }
                double value = 0;
                prF64ParsePrefix(prTextBufferView(&digits), &value);
                prTextBufferReset(&digits);
                lex.number = value;
            }
        }
        if (followsNumber())
            fail("an identifier starts immediately after a number");
        lex.token = JsToken_Number;
    }

    // Returns true if a script's code is at an HTML-like comment (ecma262/#sec-html-like-comments), which runs to the
    // end of its line as a single-line comment does: <!--, or --> where it begins a line. A module has none.
    bool htmlComment(uint32_t c) const {
        if (module)
            return false;
        if (c == '<')
            return peekChar(1) == '!' && peekChar(2) == '-' && peekChar(3) == '-';
        bool lineStart = lex.newlineBefore || (lex.tokenEnd == 0 && !parameterText);
        return c == '-' && lineStart && peekChar(1) == '-' && peekChar(2) == '>';
    }

    // Skips white space (ecma262/#sec-white-space) and comments (ecma262/#sec-comments), and notes whether they held a
    // line terminator.
    void skipSpace() {
        for (;;) {
            uint32_t c = peekChar();
            if (c == '\n' || c == '\r') {
                if (c == '\r' && peekChar(1) == '\n')
                    ++lex.at;
                ++lex.at;
                ++lex.line;
                lex.newlineBefore = true;
            } else if (c == ' ' || c == '\t' || c == '\v' || c == '\f') {
                ++lex.at;
            } else if ((c == '/' && peekChar(1) == '/') || htmlComment(c)) {
                while (lex.at < source.size && peekChar() != '\n' && peekChar() != '\r') {
                    uint32_t size = 0;
                    uint32_t value = codePoint(lex.at, &size);
                    if (jsIsLineTerminator(value))
                        break;
                    lex.at += size;
                }
            } else if (c == '/' && peekChar(1) == '*') {
                lex.at += 2;
                for (;;) {
                    if (lex.at >= source.size) {
                        fail("unterminated comment");
                        return;
                    }
                    if (peekChar() == '*' && peekChar(1) == '/') {
                        lex.at += 2;
                        break;
                    }
                    uint32_t size = 0;
                    uint32_t value = codePoint(lex.at, &size);
                    if (jsIsLineTerminator(value)) {
                        if (value != '\r' || peekChar(1) != '\n')
                            ++lex.line;
                        lex.newlineBefore = true;
                    }
                    lex.at += size;
                }
            } else if (c >= 0x80) {
                uint32_t size = 0;
                uint32_t value = codePoint(lex.at, &size);
                if (jsIsWhiteSpace(value)) {
                    lex.at += size;
                } else if (jsIsLineTerminator(value)) {
                    lex.at += size;
                    ++lex.line;
                    lex.newlineBefore = true;
                } else {
                    return;
                }
            } else {
                return;
            }
        }
    }

    // Reads the Punctuator (ecma262/#prod-Punctuator) at the position, the longest of those that match.
    void readPunctuator() {
        struct Punctuator {
            PrStringView text;
            JsToken token;
        };
        static const Punctuator kPunctuators[] = {
            {">>>=", JsToken_ShiftRightUnsignedAssign}, {"...", JsToken_Ellipsis},
            {"===", JsToken_StrictEqual}, {"!==", JsToken_StrictNotEqual}, {"**=", JsToken_StarStarAssign},
            {"<<=", JsToken_ShiftLeftAssign}, {">>=", JsToken_ShiftRightAssign}, {">>>", JsToken_ShiftRightUnsigned},
            {"&&=", JsToken_AmpersandAmpersandAssign}, {"||=", JsToken_BarBarAssign},
            {"\?\?=", JsToken_QuestionQuestionAssign}, {"=>", JsToken_Arrow}, {"==", JsToken_Equal},
            {"!=", JsToken_NotEqual}, {"<=", JsToken_LessEqual}, {">=", JsToken_GreaterEqual},
            {"&&", JsToken_AmpersandAmpersand}, {"||", JsToken_BarBar}, {"??", JsToken_QuestionQuestion},
            {"?.", JsToken_QuestionDot}, {"++", JsToken_PlusPlus}, {"--", JsToken_MinusMinus},
            {"+=", JsToken_PlusAssign}, {"-=", JsToken_MinusAssign}, {"*=", JsToken_StarAssign},
            {"/=", JsToken_SlashAssign}, {"%=", JsToken_PercentAssign}, {"&=", JsToken_AmpersandAssign},
            {"|=", JsToken_BarAssign}, {"^=", JsToken_CaretAssign}, {"**", JsToken_StarStar},
            {"<<", JsToken_ShiftLeft}, {">>", JsToken_ShiftRight}, {"{", JsToken_LeftBrace},
            {"}", JsToken_RightBrace}, {"(", JsToken_LeftParen}, {")", JsToken_RightParen},
            {"[", JsToken_LeftBracket}, {"]", JsToken_RightBracket}, {".", JsToken_Dot}, {";", JsToken_Semicolon},
            {",", JsToken_Comma}, {"<", JsToken_Less}, {">", JsToken_Greater}, {"+", JsToken_Plus},
            {"-", JsToken_Minus}, {"*", JsToken_Star}, {"/", JsToken_Slash}, {"%", JsToken_Percent},
            {"&", JsToken_Ampersand}, {"|", JsToken_Bar}, {"^", JsToken_Caret}, {"!", JsToken_Bang},
            {"~", JsToken_Tilde}, {"?", JsToken_Question}, {":", JsToken_Colon}, {"=", JsToken_Assign},
        };
        for (const Punctuator& p : kPunctuators) {
            if (lex.at + p.text.size <= source.size && PrStringView{source.data + lex.at, p.text.size} == p.text) {
                // `?.` before a digit is a conditional followed by a number.
                if (p.token == JsToken_QuestionDot && peekChar(2) >= '0' && peekChar(2) <= '9')
                    continue;
                lex.at += p.text.size;
                lex.token = p.token;
                return;
            }
        }
        fail("unexpected character");
    }

    void next() {
        if (failed)
            return;
        lex.previousEnd = lex.tokenEnd;
        lex.newlineBefore = false;
        skipSpace();
        lex.tokenStart = lex.at;
        if (failed)
            return;
        if (lex.at >= source.size) {
            lex.token = JsToken_End;
            lex.tokenEnd = lex.at;
            return;
        }
        uint32_t c = peekChar();
        uint32_t size = 0;
        if (c == '"' || c == '\'') {
            readString(c);
        } else if (c == '`') {
            ++lex.at;
            readTemplatePart();
        } else if ((c >= '0' && c <= '9') || (c == '.' && peekChar(1) >= '0' && peekChar(1) <= '9')) {
            readNumber();
        } else if (c == '\\' || isIdentifierStart(c < 0x80 ? c : codePoint(lex.at, &size))) {
            readName();
        } else if (c == '#' && lex.at + 1 < source.size && (peekChar(1) == '\\' ||
                isIdentifierStart(peekChar(1) < 0x80 ? peekChar(1) : codePoint(lex.at + 1, &size)))) {
            readPrivateName();
        } else {
            readPunctuator();
        }
        lex.tokenEnd = lex.at;
    }

    // Reads a PrivateIdentifier (ecma262/#prod-PrivateIdentifier) after its `#`, interned with the `#`, which no other
    // name has.
    void readPrivateName() {
        ++lex.at;
        size_t start = lex.at;
        readName();
        PrRawString text = prRawStringCopy("#");
        if (lex.escaped)
            prRawStringAppend(&text, jsStringView(jsNameString(heap, lex.name)));
        else
            prRawStringAppend(&text, {source.data + start, lex.at - start});
        lex.name = jsNameFromText(heap, prRawStringView(&text));
        prRawStringReset(&text);
        lex.escaped = true;
        lex.token = JsToken_PrivateName;
    }

    // Reads an IdentifierName (ecma262/#prod-IdentifierName). A name written with an escape is the name that the
    // escapes spell, and it is no keyword.
    void readName() {
        JsStringBuilder units{};
        lex.escaped = false;
        bool first = true;
        while (lex.at < source.size) {
            uint32_t size = 0;
            uint32_t c = codePoint(lex.at, &size);
            if (c == '\\') {
                if (peekChar(1) != 'u') {
                    fail("malformed escape in a name");
                    break;
                }
                lex.at += 2;
                uint32_t value = 0;
                if (!hexEscape(peekChar() == '{' ? 0 : 4, &value))
                    break;
                if (first ? !isIdentifierStart(value) : !isIdentifierPart(value)) {
                    fail("an escape in a name spells a code point that a name cannot hold");
                    break;
                }
                lex.escaped = true;
                units.appendCodePoint(value);
                first = false;
                continue;
            }
            if (!(first ? isIdentifierStart(c) : isIdentifierPart(c)))
                break;
            units.appendCodePoint(c);
            lex.at += size;
            first = false;
        }
        lex.token = JsToken_Name;
        if (lex.escaped) {
            lex.name = jsNameFromText(heap, {units.text.data, units.text.size});
            units.reset();
            return;
        }
        units.reset();
        PrStringView text = tokenText();
        if (text == "typeof")
            lex.token = JsToken_Typeof;
        else if (text == "void")
            lex.token = JsToken_Void;
        else if (text == "delete")
            lex.token = JsToken_Delete;
        else if (text == "in")
            lex.token = JsToken_In;
        else if (text == "instanceof")
            lex.token = JsToken_Instanceof;
    }

    PrStringView tokenText() const {
        return {source.data + lex.tokenStart, lex.at - lex.tokenStart};
    }

    // Returns true if the token is the word, written without escapes, as a keyword must be.
    bool isName(PrStringView word) const {
        return lex.token == JsToken_Name && !lex.escaped &&
            PrStringView{source.data + lex.tokenStart, lex.tokenEnd - lex.tokenStart} == word;
    }

    // Returns true if a name's text is reserved (ecma262/#sec-keywords-and-reserved-words): always, or in strict code.
    bool isReservedText(PrStringView text) const {
        return isWordIn(text, kReserved, countOf(kReserved)) ||
            (strict && isWordIn(text, kStrictReserved, countOf(kStrictReserved))) ||
            ((context.awaitReserved || context.async || module) && text == "await") || (context.generator && text == "yield");
    }

    // Returns true if the token cannot be a binding or a reference: a punctuator, or a reserved word, however written.
    bool isReserved() const {
        if (lex.token != JsToken_Name)
            return true;
        if (!lex.escaped)
            return isReservedText({source.data + lex.tokenStart, lex.tokenEnd - lex.tokenStart});
        PrStringView text = jsStringView(jsNameString(heap, lex.name));
        bool reserved = isReservedText(text);
        return reserved;
    }

    // Returns true if a name that strict code reads is reserved there, for a function that turns strict after its name
    // and parameters were read.
    bool isStrictReservedName(uint32_t name) const {
        PrStringView text = jsStringView(jsNameString(heap, name));
        PrStringView view = text;
        bool reserved = isWordIn(view, kStrictReserved, countOf(kStrictReserved)) ||
            view == "eval" || view == "arguments";
        return reserved;
    }

    uint32_t tokenName() {
        if (lex.escaped)
            return lex.name;
        return jsNameFromText(heap, {source.data + lex.tokenStart, lex.tokenEnd - lex.tokenStart});
    }

    bool eat(JsToken token) {
        if (lex.token != token)
            return false;
        next();
        return true;
    }

    bool expect(JsToken token, PrStringView message) {
        if (eat(token))
            return true;
        return fail(message);
    }

    // Automatic semicolon insertion (ecma262/#sec-automatic-semicolon-insertion): a statement ends at a semicolon, or
    // before a closing brace, the end, or a line break.
    bool semicolon() {
        if (eat(JsToken_Semicolon))
            return true;
        if (lex.token == JsToken_RightBrace || lex.token == JsToken_End || lex.newlineBefore)
            return true;
        return fail("expected a semicolon");
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Nodes

    uint32_t node(JsNodeKind kind) {
        JsNode n = {};
        n.kind = kind;
        n.line = lex.line;
        n.name = kJsNone;
        n.first = kJsNone;
        n.second = kJsNone;
        n.third = kJsNone;
        n.fourth = kJsNone;
        tree->nodes.push(n);
        return tree->nodes.count - 1;
    }

    JsNode& at(uint32_t index) {
        return tree->nodes.data[index];
    }

    void setList(uint32_t index, const RawArray<uint32_t>& items) {
        at(index).listStart = tree->lists.count;
        at(index).listCount = items.count;
        tree->lists.append(items.data, items.count);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Expressions

    // An Expression (ecma262/#prod-Expression): assignments joined by commas.
    uint32_t parseExpression(bool allowIn = true) {
        uint32_t first = parseAssignment(allowIn);
        if (lex.token != JsToken_Comma)
            return first;
        RawArray<uint32_t> items{};
        items.push(first);
        while (eat(JsToken_Comma))
            items.push(parseAssignment(allowIn));
        uint32_t sequence = node(JsNodeKind_Sequence);
        setList(sequence, items);
        items.reset();
        return sequence;
    }

    // Returns true if the tokens from a `(` are an arrow function's parameters: a balanced group followed by `=>`.
    // Returns true if a slash after the token starts a regular expression rather than a division: after a punctuator or
    // a keyword that an expression follows, and not after a name, a literal or a closing delimiter.
    bool regExpFollows(bool generator, bool awaits) const {
        switch (lex.token) {
            case JsToken_Name: {
                static constexpr PrStringView kKeywords[] = {
                    "return", "typeof", "instanceof", "in", "new", "delete", "void", "throw", "case", "do", "else",
                    "extends",
                };
                for (PrStringView keyword : kKeywords) {
                    if (isName(keyword))
                        return true;
                }
                // yield and await begin an expression where they are keywords, as `generator` and `awaits` say for the
                // function that the scan is in, and are names elsewhere. (of, which a for's head alone makes a keyword,
                // is the scan's to decide.)
                if (isName("yield"))
                    return generator;
                if (isName("await"))
                    return awaits || module;
                return false;
            }
            case JsToken_PrivateName:
            case JsToken_Number:
            case JsToken_BigInt:
            case JsToken_String:
            case JsToken_Template:
            case JsToken_RightParen:
            case JsToken_RightBracket:
            case JsToken_RightBrace:
            case JsToken_PlusPlus:
            case JsToken_MinusMinus:
                return false;
            default:
                return true;
        }
    }

    // Returns true if the parenthesis at the token begins an arrow function's parameters: the token after its match is
    // => on the same line. It scans to the match, reading templates and regular expressions as the parser does, and
    // records for each parenthesis that it opens on the way whether an arrow follows it, so that nested parentheses are
    // not scanned again, and the scans of a source take time in proportion to its size. A parenthesis that the scan
    // leaves open, at the source's end or at an error, has no arrow after it.
    //
    // A slash after a closing parenthesis or brace starts a regular expression only where a statement may begin: after
    // the head of an if, a while, a for or a with, and after a block or the body of a function declaration, but not
    // after an object literal, a function expression or an arrow function's body.
    bool arrowAhead() {
        uintptr_t key = uintptr_t(lex.tokenStart) + 1;
        uint32_t known = arrows.find(key) != kArrayMissing ? *arrows.findOrInsert(key, 0) : 0;
        if (known != 0)
            return known == 1;
        LexerState saved = lex;
        uint32_t savedNodes = tree->nodes.count;
        uint32_t savedStrings = tree->stringStarts.count;
        uint32_t savedText = tree->text.count;
        enum : uint8_t { Open_Paren, Open_Bracket, Open_Brace, Open_Substitution, Open_Concise };
        // A delimiter that is open: a parenthesis by its offset plus one, and whether a statement may begin after it
        // closes, so that a slash there starts a regular expression. The parameters and the body of a function whose
        // kind the scan knows, braced or an arrow's concise one, say whether yield and await are keywords in it. A
        // concise body ends at the comma, the semicolon or the closing delimiter that ends its expression.
        struct Open {
            uintptr_t paren;
            uint8_t kind;
            bool statementAfter;
            uint8_t body;           // a parenthesis of a function's parameters: 1 of an expression, 2 of a declaration
            bool forHead;           // a parenthesis of a for's head, in which of is a keyword
            bool arrowBody;         // an arrow's braced body, after which no operator can continue the arrow
            bool function;          // a function's parameters or body, of the kind that the next two give
            bool generator;
            bool async;
            uint32_t outer;         // the entry of the function that encloses a function's, or kJsNone
        };
        uintptr_t closed = 0;         // the parenthesis that the last token closed, whose next token decides it
        bool regExpHere = false;      // a slash at the token starts a regular expression
        bool statement = false;       // a statement may begin at the token
        bool head = false;            // a parenthesis at the token is the head of an if, a while, a for or a with
        bool forNext = false;         // the head is a for's
        uint8_t function = 0;         // the token is in a function's head before its parameters: 1 or 2, as `body`
        uint8_t body = 0;             // a brace at the token opens a function's body: 1 or 2, as Open::body
        bool arrowBefore = false;     // the token follows =>
        bool afterDot = false;        // the token follows . or ?., so a name is a property's
        bool asyncBefore = false;     // the token follows async
        bool starBefore = false;      // the token follows *
        bool generatorNext = false;   // the token is in the head of a generator, whose parameters come next
        bool asyncNext = false;       // the token is in the head of an async function or arrow
        bool bodyKnown = false;       // the token follows the parameters of a function whose kind the scan knows, or =>
        bool generatorBody = false;   // and the body there is a generator's
        bool asyncBody = false;       // and an async function's
        bool afterParen = false;      // the token follows ), so a brace there opens a block or a function's body
        bool asyncStatement = false;  // the token follows async where a statement may begin
        bool labelBefore = false;     // the token follows a name where a statement may begin, so a colon ends a label
        bool staticBefore = false;    // the token follows static, so a brace opens a class's static block
        uint32_t caseColon = kJsNone; // the open delimiters where a case's colon would end its expression, or kJsNone
        uint32_t conditionals = 0;    // and the conditional operators open in that expression, whose colons come first
        uint32_t classBody = kJsNone; // the open delimiters where a class declaration's body opens, or kJsNone
        uint32_t innermost = kJsNone; // the entry of the innermost function that the scan entered, or kJsNone
        RawArray<Open> open{};

        // Delimiters open and close through these, which keep the innermost function.
        auto push = [&](Open entry) {
            entry.outer = innermost;
            if (entry.function)
                innermost = open.count;
            open.push(entry);
        };
        auto pop = [&] {
            if (open.last().function)
                innermost = open.last().outer;
            open.pop();
        };
        // Whether yield and await are keywords at the token: as the innermost function that the scan entered has them,
        // and as the parser's context has them outside every such function.
        auto keywords = [&](bool* generator, bool* awaits) {
            *generator = innermost != kJsNone ? open.data[innermost].generator : context.generator;
            *awaits = innermost != kJsNone ? open.data[innermost].async : context.awaitReserved || context.async;
        };
        do {
            if (closed != 0) {
                *arrows.findOrInsert(closed, 0) = lex.token == JsToken_Arrow && !lex.newlineBefore ? 1 : 2;
                closed = 0;
            }
            // An arrow's concise body begins after its =>, and ends before the token that ends its expression.
            if (arrowBefore && lex.token != JsToken_LeftBrace)
                push({.kind = Open_Concise, .function = true, .generator = false, .async = asyncBody});
            if ((lex.token == JsToken_Slash || lex.token == JsToken_SlashAssign) && regExpHere) {
                parseRegExp();
                regExpHere = false;
                statement = false;
                afterDot = asyncBefore = starBefore = bodyKnown = arrowBefore = false;
                generatorNext = asyncNext = false;
                continue;
            }
            bool ends = lex.token == JsToken_Comma || lex.token == JsToken_Semicolon || lex.token == JsToken_RightParen ||
                lex.token == JsToken_RightBracket || lex.token == JsToken_RightBrace;
            while (ends && open.count != 0 && open.last().kind == Open_Concise)
                pop();
            // A line break where no operator continues the expression before it ends its statement, so a statement
            // begins at a name or a brace there (ecma262/#sec-rules-of-automatic-semicolon-insertion).
            bool continues = lex.token == JsToken_Name && (afterDot || isName("in") || isName("instanceof") ||
                isName("of"));
            if (lex.newlineBefore && !regExpHere && !continues &&
                    (lex.token == JsToken_Name || lex.token == JsToken_LeftBrace))
                statement = true;
            bool generatorHere = false;
            bool awaitsHere = false;
            keywords(&generatorHere, &awaitsHere);
            // A name after . or ?. is a property's, whatever keyword it spells.
            bool propertyName = afterDot;
            bool regExpNext = !propertyName && regExpFollows(generatorHere, awaitsHere);
            bool statementNext = false;
            bool generatorHead = false;
            bool asyncHead = false;
            bool bodyKnownNext = false;
            bool generatorBodyNext = false;
            bool asyncBodyNext = false;
            bool headNext = false;
            uint8_t functionNext = 0;
            uint8_t bodyNext = 0;
            switch (lex.token) {
                case JsToken_LeftParen:
                    // The parameters of a function whose head says its kind: function's, a generator or async method's,
                    // and an async arrow's.
                    push({
                        .paren = lex.tokenStart + 1,
                        .kind = Open_Paren,
                        .statementAfter = head,
                        .body = function,
                        .forHead = forNext,
                        .function = function != 0 || generatorNext || asyncNext || asyncBefore,
                        .generator = generatorNext,
                        .async = asyncNext || asyncBefore,
                    });
                    break;
                case JsToken_LeftBracket:
                    push({.kind = Open_Bracket});
                    break;
                case JsToken_LeftBrace: {
                    // A block, or a function's body, holds statements; an object literal does not. A brace after a
                    // parenthesis is a block or a body, as a method's is, as is a class's static block, and a class
                    // declaration's body ends where a statement may begin.
                    bool declaredClass = classBody == open.count;
                    bool block = !declaredClass &&
                        (body != 0 || arrowBefore || statement || bodyKnown || afterParen || staticBefore);
                    push({
                        .kind = Open_Brace,
                        .statementAfter = declaredClass || body == 2 || (body == 0 && !arrowBefore && statement),
                        .arrowBody = arrowBefore,
                        .function = bodyKnown,
                        .generator = generatorBody,
                        .async = asyncBody,
                    });
                    if (declaredClass)
                        classBody = kJsNone;
                    statementNext = block;
                    break;
                }
                case JsToken_Template:
                    // A part that ends in a substitution opens it, whose expression may begin with a regular
                    // expression.
                    if (lex.op != 1) {
                        push({.kind = Open_Substitution});
                        regExpNext = true;
                    }
                    break;
                case JsToken_RightBrace:
                    if (open.count != 0 && open.last().kind == Open_Substitution) {
                        // The substitution ends, and the template goes on with its next part.
                        pop();
                        readTemplatePart();
                        if (!failed && lex.op != 1) {
                            push({.kind = Open_Substitution});
                            regExpNext = true;
                        }
                    } else if (open.count != 0) {
                        // No operator follows an arrow's body, so a slash there begins the next statement's regular
                        // expression.
                        regExpNext = open.last().statementAfter || open.last().arrowBody;
                        statementNext = open.last().statementAfter;
                        pop();
                    }
                    break;
                case JsToken_RightBracket:
                    if (open.count != 0)
                        pop();
                    break;
                case JsToken_RightParen:
                    if (open.count != 0) {
                        const Open& paren = open.last();
                        if (paren.kind == Open_Paren) {
                            closed = paren.paren;
                            regExpNext = statementNext = paren.statementAfter;
                            bodyNext = paren.body;
                            // The body of a function whose kind its parameters knew follows them.
                            bodyKnownNext = paren.function;
                            generatorBodyNext = paren.generator;
                            asyncBodyNext = paren.async;
                        }
                        pop();
                    }
                    break;
                case JsToken_Arrow:
                    // An arrow's body, of its own kind: async if its parameters were an async arrow's.
                    bodyKnownNext = true;
                    asyncBodyNext = bodyKnown ? asyncBody : asyncNext;
                    break;
                case JsToken_Semicolon:
                    statementNext = true;
                    break;
                case JsToken_Question:
                    if (caseColon == open.count)
                        ++conditionals;
                    break;
                case JsToken_Colon:
                    // An operand follows a colon: a property's value, a conditional's, or the statement after a label
                    // or a case.
                    regExpNext = true;
                    statementNext = labelBefore;
                    if (caseColon == open.count) {
                        if (conditionals == 0) {
                            statementNext = true;
                            caseColon = kJsNone;
                        } else {
                            --conditionals;
                        }
                    }
                    break;
                case JsToken_PlusPlus:
                case JsToken_MinusMinus:
                    // On a line of its own, ++ or -- is a prefix operator, which an operand follows.
                    if (lex.newlineBefore)
                        regExpNext = true;
                    break;
                case JsToken_Star:
                    // function*'s star makes its head a generator's, and a method's star its name's.
                    functionNext = function;
                    generatorHead = function != 0;
                    asyncHead = asyncNext || asyncBefore;
                    break;
                case JsToken_Name:
                    // A property's name is no keyword.
                    if (propertyName)
                        break;
                    if (isName("if") || isName("while") || isName("for") || isName("with") || isName("switch"))
                        headNext = true;
                    else if (isName("catch"))
                        headNext = statementNext = true;
                    else if (isName("class") && statement)
                        classBody = open.count;
                    else if (isName("await") && head)
                        headNext = true;
                    else if (isName("of") && open.count != 0 && open.last().forHead)
                        regExpNext = true;
                    else if (isName("else") || isName("do") || isName("try") || isName("finally"))
                        statementNext = true;
                    else if (isName("debugger"))
                        statementNext = regExpNext = true;
                    else if (isName("case") || (isName("default") && statement)) {
                        caseColon = open.count;
                        conditionals = 0;
                    } else if (isName("function"))
                        functionNext = statement || asyncStatement ? 2 : 1;
                    else if (function != 0)
                        functionNext = function;
                    // async before function makes its head an async function's. A name in a head keeps its kind, and
                    // after * or async it is a method's, or an async arrow's one parameter.
                    if (isName("function")) {
                        asyncHead = asyncBefore;
                    } else {
                        generatorHead = generatorNext || starBefore;
                        asyncHead = asyncNext || asyncBefore;
                    }
                    break;
                default:
                    break;
            }
            if (lex.token == JsToken_End)
                break;
            regExpHere = regExpNext;
            bool statementWas = statement;
            statement = statementNext;
            asyncBefore = lex.token == JsToken_Name && !propertyName && isName("async");
            asyncStatement = asyncBefore && statementWas;
            labelBefore = lex.token == JsToken_Name && !propertyName && statementWas;
            staticBefore = lex.token == JsToken_Name && !propertyName && isName("static");
            afterParen = lex.token == JsToken_RightParen;
            starBefore = lex.token == JsToken_Star;
            afterDot = lex.token == JsToken_Dot || lex.token == JsToken_QuestionDot;
            generatorNext = generatorHead;
            asyncNext = asyncHead;
            bodyKnown = bodyKnownNext;
            generatorBody = generatorBodyNext;
            asyncBody = asyncBodyNext;
            forNext = headNext && (isName("for") || (forNext && isName("await")));
            head = headNext;
            function = functionNext;
            body = bodyNext;
            arrowBefore = lex.token == JsToken_Arrow;
            next();
        } while (open.count != 0 && !failed);
        if (closed != 0 && !failed)
            *arrows.findOrInsert(closed, 0) = lex.token == JsToken_Arrow && !lex.newlineBefore ? 1 : 2;
        // The parentheses that the scan left open close nowhere that it reached, so no arrow follows them.
        for (const Open& left : open) {
            if (left.kind == Open_Paren)
                *arrows.findOrInsert(left.paren, 0) = 2;
        }
        bool arrow = !failed && lex.token == JsToken_Arrow && !lex.newlineBefore;
        open.reset();
        lex = saved;
        failed = false;
        tree->nodes.count = savedNodes;
        tree->stringStarts.count = savedStrings;
        tree->text.count = savedText;
        return arrow;
    }

    // A YieldExpression (ecma262/#prod-YieldExpression) after `yield`: a value, if one follows on the same line, or
    // each value of an iterable for yield*.
    uint32_t parseYield(bool allowIn) {
        if (context.parameters)
            return failNode("a generator's parameters cannot yield");
        next();
        uint32_t yield = node(JsNodeKind_Yield);
        bool delegate = !lex.newlineBefore && eat(JsToken_Star);
        bool operand = delegate;
        if (!delegate && !lex.newlineBefore) {
            switch (lex.token) {
                case JsToken_RightParen:
                case JsToken_RightBracket:
                case JsToken_RightBrace:
                case JsToken_Comma:
                case JsToken_Semicolon:
                case JsToken_Colon:
                case JsToken_Question:
                case JsToken_End:
                case JsToken_In:
                    break;
                default:
                    operand = !isName("of");
                    break;
            }
        }
        if (delegate)
            at(yield).flags |= JsNodeFlag_Delegate;
        if (operand) {
            uint32_t value = parseAssignment(allowIn);
            at(yield).first = value;
        }
        return yield;
    }

    // Returns true if the token is `async` that begins an async function or arrow: `function`, a name or `(` follow it
    // on the same line, and an arrow follows a name or the parentheses.
    bool asyncAhead(bool* arrow) {
        if (!isName("async"))
            return false;
        LexerState saved = lex;
        next();
        bool found = false;
        *arrow = false;
        if (!lex.newlineBefore) {
            if (isName("function")) {
                found = true;
            } else if (lex.token == JsToken_Name && !isReserved()) {
                next();
                found = *arrow = lex.token == JsToken_Arrow && !lex.newlineBefore;
            } else if (lex.token == JsToken_LeftParen) {
                found = *arrow = arrowAhead();
            }
        }
        lex = saved;
        return found;
    }

    // An AssignmentExpression (ecma262/#prod-AssignmentExpression).
    uint32_t parseAssignment(bool allowIn = true) {
        if (jsStackPassed(heap))
            return failTooDeep();
        if (context.generator && isName("yield"))
            return parseYield(allowIn);
        bool asyncArrow = false;
        if (asyncAhead(&asyncArrow) && asyncArrow) {
            size_t start = lex.tokenStart;
            next();
            RawArray<uint32_t> params{};
            JsNodeFlags flags = JsNodeFlag_Async;
            // An async arrow's parameters are an async function's: await is no name there.
            bool outerAwaitReserved = context.awaitReserved;
            context.awaitReserved = true;
            bool ok = true;
            if (lex.token == JsToken_Name) {
                if (isReserved()) {
                    ok = fail("await cannot be a parameter of an async arrow");
                } else {
                    uint32_t param = node(JsNodeKind_Identifier);
                    at(param).name = tokenName();
                    next();
                    params.push(param);
                }
            } else {
                next();
                ok = parseParameters(&params, &flags);
            }
            context.awaitReserved = outerAwaitReserved;
            if (!ok) {
                params.reset();
                return kJsNone;
            }
            return parseArrowBody(params, flags, start);
        }
        // An arrow function: `name =>` or a parenthesized list followed by `=>`.
        if (lex.token == JsToken_Name && !isReserved()) {
            LexerState saved = lex;
            uint32_t name = tokenName();
            next();
            if (lex.token == JsToken_Arrow && !lex.newlineBefore) {
                RawArray<uint32_t> params{};
                uint32_t param = node(JsNodeKind_Identifier);
                at(param).name = name;
                params.push(param);
                return parseArrowBody(params, 0, saved.tokenStart);
            }
            lex = saved;
        }
        if (lex.token == JsToken_LeftParen && arrowAhead()) {
            size_t start = lex.tokenStart;
            next();
            RawArray<uint32_t> params{};
            JsNodeFlags flags = 0;
            if (!parseParameters(&params, &flags))
                return kJsNone;
            return parseArrowBody(params, flags, start);
        }

        uint32_t left = parseConditional(allowIn);
        if (!isAssignment(lex.token))
            return left;
        // A logical assignment's target must be a name or a property, as the others' may be a sloppy call.
        bool logical = lex.token == JsToken_AmpersandAmpersandAssign || lex.token == JsToken_BarBarAssign ||
            lex.token == JsToken_QuestionQuestionAssign;
        if (lex.token == JsToken_Assign ? !toTarget(left, true) : !isTarget(left, !logical))
            return kJsNone;
        JsToken op = lex.token;
        next();
        uint32_t value = parseAssignment(allowIn);
        uint32_t assign = node(JsNodeKind_Assign);
        at(assign).op = op;
        at(assign).first = left;
        at(assign).second = value;
        return assign;
    }

    bool isEvalOrArguments(uint32_t name) {
        PrStringView text = jsStringView(jsNameString(heap, name));
        PrStringView view = text;
        bool result = view == "eval" || view == "arguments";
        return result;
    }

    // An ArrowFunction's (ecma262/#prod-ArrowFunction) ConciseBody (ecma262/#prod-ConciseBody), after its `=>`.
    uint32_t parseArrowBody(RawArray<uint32_t>& params, JsNodeFlags flags, size_t start) {
        if (!expect(JsToken_Arrow, "expected =>")) {
            params.reset();
            return kJsNone;
        }
        uint32_t function = node(JsNodeKind_Function);
        at(function).flags = flags | JsNodeFlag_Arrow;
        setList(function, params);
        params.reset();
        // An arrow's parameters are its context's, and its body is a function's own, where await and yield are names
        // again.
        FunctionContext outerContext = context;
        context.awaitReserved = false;
        context.generator = false;
        context.async = (flags & JsNodeFlag_Async) != 0;
        context.parameters = false;
        ++functionDepth;
        if (lex.token == JsToken_LeftBrace) {
            bool outerStrict = strict;
            uint32_t body = parseFunctionBody(function);
            strict = outerStrict;
            at(function).first = body;
        } else {
            uint32_t body = parseAssignment();
            at(function).first = body;
            at(function).flags |= JsNodeFlag_Concise;
            if (strict)
                at(function).flags |= JsNodeFlag_Strict;
            checkFunction(function, false);
        }
        spanFrom(function, start);
        --functionDepth;
        context.awaitReserved = outerContext.awaitReserved;
        context.generator = outerContext.generator;
        context.async = outerContext.async;
        context.parameters = outerContext.parameters;
        return function;
    }

    // A ConditionalExpression (ecma262/#prod-ConditionalExpression).
    uint32_t parseConditional(bool allowIn) {
        uint32_t test = parseBinary(1, allowIn);
        if (!eat(JsToken_Question))
            return test;
        uint32_t consequent = parseAssignment(true);
        if (!expect(JsToken_Colon, "expected :"))
            return kJsNone;
        uint32_t alternate = parseAssignment(allowIn);
        uint32_t conditional = node(JsNodeKind_Conditional);
        at(conditional).first = test;
        at(conditional).second = consequent;
        at(conditional).third = alternate;
        return conditional;
    }

    // The binary operators, by precedence from `minimum`, up to a ShortCircuitExpression
    // (ecma262/#prod-ShortCircuitExpression).
    uint32_t parseBinary(uint32_t minimum, bool allowIn) {
        uint32_t left = parseUnary();
        for (;;) {
            JsToken op = lex.token;
            uint32_t level = precedence(op, allowIn);
            if (level == 0 || level < minimum || failed)
                return left;
            next();
            // Exponentiation is right-associative, and the others left-associative.
            uint32_t right = parseBinary(op == JsToken_StarStar ? level : level + 1, allowIn);
            // A private name stands only as the left of `in`.
            bool privateLeft = left != kJsNone && at(left).kind == JsNodeKind_PrivateName;
            if ((privateLeft && op != JsToken_In) || (right != kJsNone && at(right).kind == JsNodeKind_PrivateName))
                return failNode("a private name stands only before in");
            bool logical = op == JsToken_AmpersandAmpersand || op == JsToken_BarBar || op == JsToken_QuestionQuestion;
            if (logical && (mixesCoalesce(op, left) || mixesCoalesce(op, right)))
                return failNode("?? cannot mix with && or || without parentheses");
            uint32_t binary = node(logical ? JsNodeKind_Logical : JsNodeKind_Binary);
            at(binary).op = op;
            at(binary).first = left;
            at(binary).second = right;
            left = binary;
        }
    }

    // Returns true if an operand of a logical operator is a logical expression that the language does not let it mix
    // with: ?? beside && or ||, without parentheses.
    bool mixesCoalesce(JsToken op, uint32_t operand) {
        if (operand == kJsNone || at(operand).kind != JsNodeKind_Logical ||
                (at(operand).flags & JsNodeFlag_Parenthesized) != 0)
            return false;
        bool coalesce = at(operand).op == JsToken_QuestionQuestion;
        return coalesce != (op == JsToken_QuestionQuestion);
    }

    // An AwaitExpression (ecma262/#prod-AwaitExpression) after `await`.
    uint32_t parseAwait() {
        if (context.parameters)
            return failNode("an async function's parameters cannot await");
        if (module && functionDepth == 0)
            topLevelAwait = true;
        next();
        uint32_t value = parseUnary();
        // An AwaitExpression is a UnaryExpression, which cannot be the base of **.
        if (lex.token == JsToken_StarStar)
            return failNode("an await expression cannot be the base of **");
        uint32_t await = node(JsNodeKind_Await);
        at(await).first = value;
        return await;
    }

    // A UnaryExpression (ecma262/#prod-UnaryExpression).
    uint32_t parseUnary() {
        if (jsStackPassed(heap))
            return failTooDeep();
        if (context.async && isName("await"))
            return parseAwait();
        JsToken op = lex.token;
        switch (op) {
            case JsToken_Bang:
            case JsToken_Tilde:
            case JsToken_Plus:
            case JsToken_Minus:
            case JsToken_Typeof:
            case JsToken_Void:
            case JsToken_Delete: {
                uint32_t line = lex.line;
                next();
                uint32_t operand = parseUnary();
                if (op == JsToken_Delete && strict && operand != kJsNone && at(operand).kind == JsNodeKind_Identifier) {
                    fail("cannot delete a name in strict mode");
                    return kJsNone;
                }
                // A private element cannot be deleted, at the end of an optional chain or in parentheses either
                // (ecma262/#sec-delete-operator-static-semantics-early-errors).
                uint32_t deleted = operand;
                if (deleted != kJsNone && at(deleted).kind == JsNodeKind_OptionalChain)
                    deleted = at(deleted).first;
                if (op == JsToken_Delete && deleted != kJsNone && (at(deleted).flags & JsNodeFlag_Private) != 0) {
                    fail("cannot delete a private element");
                    return kJsNone;
                }
                if (lex.token == JsToken_StarStar) {
                    fail("a unary expression cannot be the base of **");
                    return kJsNone;
                }
                uint32_t unary = node(JsNodeKind_Unary);
                at(unary).op = op;
                at(unary).first = operand;
                at(unary).line = line;
                return unary;
            }
            case JsToken_PlusPlus:
            case JsToken_MinusMinus: {
                next();
                uint32_t target = parseUnary();
                if (!isTarget(target, true))
                    return kJsNone;
                uint32_t update = node(JsNodeKind_Update);
                at(update).op = op;
                at(update).flags = JsNodeFlag_Prefix;
                at(update).first = target;
                return update;
            }
            default:
                break;
        }
        uint32_t operand = parsePostfix();
        return operand;
    }

    // Returns true if a Call is a CallExpression of arguments: no tagged template, and in no optional chain.
    bool isPlainCall(uint32_t call) {
        const JsNode& n = at(call);
        if (n.listCount != 0 && at(tree->lists.data[n.listStart]).kind == JsNodeKind_TemplateObject)
            return false;
        for (uint32_t link = call; link != kJsNone; link = at(link).first) {
            const JsNode& l = at(link);
            if (l.kind != JsNodeKind_Call && l.kind != JsNodeKind_Member && l.kind != JsNodeKind_Index)
                break;
            if ((l.flags & JsNodeFlag_Optional) != 0)
                return false;
            if (link != call && (l.flags & JsNodeFlag_Parenthesized) != 0)
                break;
        }
        return true;
    }

    // Returns true if an expression can be assigned to: a name, or a property, or where `call` lets it, a call in
    // sloppy code, whose AssignmentTargetType (ecma262/#sec-static-semantics-assignmenttargettype) is web-compat: an
    // assignment, an update or a for-in or for-of head may name it, and throw when it runs.
    bool isTarget(uint32_t target, bool call = false) {
        if (target == kJsNone)
            return false;
        JsNodeKind kind = at(target).kind;
        if (kind == JsNodeKind_Call && call && !strict && isPlainCall(target))
            return true;
        if (kind != JsNodeKind_Identifier && kind != JsNodeKind_Member && kind != JsNodeKind_Index)
            return fail("invalid assignment target");
        if (kind == JsNodeKind_Identifier && strict && isEvalOrArguments(at(target).name))
            return fail("cannot assign to eval or arguments in strict mode");
        return true;
    }

    // Checks that an expression can be assigned to, and reinterprets an array or an object literal as the assignment
    // pattern that its text also is.
    bool toTarget(uint32_t index, bool call = false) {
        const JsNode& n = at(index);
        bool literal = n.kind == JsNodeKind_Array || n.kind == JsNodeKind_Object;
        if (literal && (n.flags & JsNodeFlag_Parenthesized) == 0)
            return toPattern(index);
        if (n.kind == JsNodeKind_ArrayPattern || n.kind == JsNodeKind_ObjectPattern)
            return true;
        return isTarget(index, call);
    }

    // Reinterprets a pattern's element or a property's value: a target, or an assignment that gives it a default.
    bool toElement(uint32_t index) {
        JsNode& n = at(index);
        if (n.kind == JsNodeKind_Default)
            return toTarget(n.first);
        if (n.kind == JsNodeKind_Assign && (n.flags & JsNodeFlag_Parenthesized) == 0) {
            if (n.op != JsToken_Assign)
                return fail("invalid destructuring target");
            n.kind = JsNodeKind_Default;
            n.op = 0;
            return toTarget(n.first);
        }
        return toTarget(index);
    }

    // Reinterprets an array or an object literal as the AssignmentPattern (ecma262/#prod-AssignmentPattern) that its
    // text also is.
    bool toPattern(uint32_t index) {
        bool array = at(index).kind == JsNodeKind_Array;
        at(index).kind = array ? JsNodeKind_ArrayPattern : JsNodeKind_ObjectPattern;
        const JsNode& pattern = at(index);
        for (uint32_t i = 0; i < pattern.listCount; ++i) {
            uint32_t element = tree->lists.data[pattern.listStart + i];
            if (element == kJsNone)
                continue;
            JsNode& n = at(element);
            if (n.kind == JsNodeKind_Spread) {
                if (i + 1 != pattern.listCount || (n.flags & JsNodeFlag_FollowedByComma) != 0)
                    return fail("a rest element must be last");
                n.kind = JsNodeKind_Rest;
                // An object's rest is a simple target, and an array's may be a pattern.
                if (!(array ? toTarget(n.first) : isTarget(n.first)))
                    return false;
            } else if (array) {
                if (!toElement(element))
                    return false;
            } else {
                // A pattern's __proto__ is a property that it reads, as any other.
                if (n.op == JsPropertyKind_Proto)
                    n.op = JsPropertyKind_Value;
                if (n.op != JsPropertyKind_Value)
                    return fail("invalid destructuring target");
                if (!toElement(n.second))
                    return false;
            }
        }
        return true;
    }

    // Parses what a declaration or a parameter binds: a name, or an array or an object pattern of names.
    uint32_t parseBindingTarget() {
        if (jsStackPassed(heap))
            return failTooDeep();
        if (lex.token == JsToken_LeftBracket)
            return parseArrayBindingPattern();
        if (lex.token == JsToken_LeftBrace)
            return parseObjectBindingPattern();
        if (lex.token != JsToken_Name || isReserved())
            return failNode("expected a name to bind");
        uint32_t name = tokenName();
        if (strict && isEvalOrArguments(name))
            return failNode("eval and arguments cannot be bound in strict mode");
        uint32_t identifier = node(JsNodeKind_Identifier);
        at(identifier).name = name;
        next();
        return identifier;
    }

    uint32_t defaultOf(uint32_t target) {
        uint32_t value = parseAssignment();
        uint32_t element = node(JsNodeKind_Default);
        at(element).first = target;
        at(element).second = value;
        return element;
    }

    // A BindingElement (ecma262/#prod-BindingElement): a binding target, with its default if `=` follows.
    uint32_t parseBindingElement() {
        uint32_t target = parseBindingTarget();
        if (target == kJsNone || !eat(JsToken_Assign))
            return target;
        return defaultOf(target);
    }

    // An ArrayBindingPattern (ecma262/#prod-ArrayBindingPattern).
    uint32_t parseArrayBindingPattern() {
        next();
        RawArray<uint32_t> elements{};
        while (lex.token != JsToken_RightBracket && !failed) {
            if (eat(JsToken_Comma)) {
                elements.push(kJsNone);
                continue;
            }
            if (eat(JsToken_Ellipsis)) {
                uint32_t target = parseBindingTarget();
                uint32_t rest = node(JsNodeKind_Rest);
                at(rest).first = target;
                elements.push(rest);
                break;
            }
            elements.push(parseBindingElement());
            if (lex.token != JsToken_RightBracket && !expect(JsToken_Comma, "expected , or ]"))
                break;
        }
        uint32_t pattern = node(JsNodeKind_ArrayPattern);
        setList(pattern, elements);
        elements.reset();
        expect(JsToken_RightBracket, "expected ]");
        return pattern;
    }

    // An ObjectBindingPattern (ecma262/#prod-ObjectBindingPattern).
    uint32_t parseObjectBindingPattern() {
        next();
        RawArray<uint32_t> properties{};
        while (lex.token != JsToken_RightBrace && !failed) {
            if (eat(JsToken_Ellipsis)) {
                if (lex.token != JsToken_Name) {
                    fail("an object pattern's rest is a name");
                    break;
                }
                uint32_t target = parseBindingTarget();
                uint32_t rest = node(JsNodeKind_Rest);
                at(rest).first = target;
                properties.push(rest);
                break;
            }
            uint32_t property = node(JsNodeKind_Property);
            bool shorthand = lex.token == JsToken_Name && !isReserved();
            uint32_t key = parsePropertyKey(property);
            if (failed)
                break;
            at(property).first = key;
            uint32_t value = kJsNone;
            if (eat(JsToken_Colon)) {
                value = parseBindingElement();
            } else if (shorthand && (at(property).flags & JsNodeFlag_Computed) == 0) {
                // `{name}` binds the name to the property of the same name.
                if (strict && isEvalOrArguments(at(key).name)) {
                    fail("eval and arguments cannot be bound in strict mode");
                    break;
                }
                value = node(JsNodeKind_Identifier);
                at(value).name = at(key).name;
                at(property).flags |= JsNodeFlag_Shorthand;
                if (eat(JsToken_Assign))
                    value = defaultOf(value);
            } else {
                fail("expected :");
                break;
            }
            at(property).second = value;
            properties.push(property);
            if (!eat(JsToken_Comma))
                break;
        }
        uint32_t pattern = node(JsNodeKind_ObjectPattern);
        setList(pattern, properties);
        properties.reset();
        expect(JsToken_RightBrace, "expected }");
        return pattern;
    }

    // A SpreadElement (ecma262/#prod-SpreadElement) after its `...`.
    uint32_t parseSpread() {
        next();
        uint32_t value = parseAssignment();
        uint32_t spread = node(JsNodeKind_Spread);
        at(spread).first = value;
        return spread;
    }

    // An UpdateExpression (ecma262/#prod-UpdateExpression) of a postfix operator, or its operand alone.
    uint32_t parsePostfix() {
        uint32_t operand = parseLeftHandSide();
        if ((lex.token == JsToken_PlusPlus || lex.token == JsToken_MinusMinus) && !lex.newlineBefore) {
            JsToken op = lex.token;
            if (!isTarget(operand, true))
                return kJsNone;
            next();
            uint32_t update = node(JsNodeKind_Update);
            at(update).op = op;
            at(update).first = operand;
            return update;
        }
        return operand;
    }

    // A call's Arguments (ecma262/#prod-Arguments).
    bool parseArguments(RawArray<uint32_t>* args) {
        if (!expect(JsToken_LeftParen, "expected ("))
            return false;
        while (lex.token != JsToken_RightParen && !failed) {
            args->push(lex.token == JsToken_Ellipsis ? parseSpread() : parseAssignment());
            if (!eat(JsToken_Comma))
                break;
        }
        return expect(JsToken_RightParen, "expected )");
    }

    // A LeftHandSideExpression (ecma262/#prod-LeftHandSideExpression).
    uint32_t parseLeftHandSide() {
        uint32_t expression = kJsNone;
        if (isName("import") && aheadIs(JsToken_LeftParen))
            return parseSuffixes(parseImportCall(), true);
        if (lex.token == JsToken_Name && isName("new")) {
            next();
            if (lex.token == JsToken_Dot)
                return parseSuffixes(parseNewTarget(), true);
            uint32_t callee = parseMemberOnly();
            RawArray<uint32_t> args{};
            if (lex.token == JsToken_LeftParen && !parseArguments(&args)) {
                args.reset();
                return kJsNone;
            }
            expression = node(JsNodeKind_New);
            at(expression).first = callee;
            setList(expression, args);
            args.reset();
        } else {
            expression = parsePrimary();
        }
        return parseSuffixes(expression, true);
    }

    // The callee of `new`: a MemberExpression (ecma262/#prod-MemberExpression), which has no calls.
    uint32_t parseMemberOnly() {
        // new new ... recurses here, once for each new.
        if (jsStackPassed(heap))
            return failTooDeep();
        uint32_t expression = kJsNone;
        if (lex.token == JsToken_Name && isName("new")) {
            next();
            if (lex.token == JsToken_Dot)
                return parseSuffixes(parseNewTarget(), false);
            uint32_t callee = parseMemberOnly();
            RawArray<uint32_t> args{};
            if (lex.token == JsToken_LeftParen && !parseArguments(&args)) {
                args.reset();
                return kJsNone;
            }
            expression = node(JsNodeKind_New);
            at(expression).first = callee;
            setList(expression, args);
            args.reset();
        } else {
            expression = parsePrimary();
        }
        return parseSuffixes(expression, false);
    }

    // The member accesses, calls and template tags after an expression. A chain with a ?. is an OptionalChain
    // (ecma262/#prod-OptionalChain), which ends where the suffixes do, so that a nullish link skips the rest of it.
    uint32_t parseSuffixes(uint32_t expression, bool allowCalls) {
        bool chained = false;
        for (;;) {
            if (failed)
                return kJsNone;
            uint32_t optional = 0;
            if (lex.token == JsToken_QuestionDot) {
                if (!allowCalls)
                    return failNode("an optional chain cannot be the callee of new");
                if (at(expression).kind == JsNodeKind_Super)
                    return failNode("super cannot begin an optional chain");
                next();
                chained = true;
                optional = JsNodeFlag_Optional;
                if (lex.token != JsToken_LeftParen && lex.token != JsToken_LeftBracket) {
                    // a?.name: the ?. stands for the dot.
                    bool isPrivate = lex.token == JsToken_PrivateName;
                    if (lex.token != JsToken_Name && lex.token < JsToken_Typeof && !isPrivate)
                        return failNode("expected a property name");
                    if (isPrivate && !referencePrivate(lex.name))
                        return kJsNone;
                    uint32_t member = node(JsNodeKind_Member);
                    at(member).first = expression;
                    at(member).name = isPrivate ? lex.name : tokenName();
                    at(member).flags |= optional | (isPrivate ? JsNodeFlag_Private : 0);
                    next();
                    expression = member;
                    continue;
                }
            }
            if (lex.token == JsToken_Dot) {
                next();
                bool isPrivate = lex.token == JsToken_PrivateName;
                if (lex.token != JsToken_Name && lex.token < JsToken_Typeof && !isPrivate) {
                    fail("expected a property name");
                    return kJsNone;
                }
                if (isPrivate && at(expression).kind == JsNodeKind_Super)
                    return failNode("super has no private names");
                if (isPrivate && !referencePrivate(lex.name))
                    return kJsNone;
                uint32_t member = node(JsNodeKind_Member);
                at(member).first = expression;
                at(member).name = isPrivate ? lex.name : tokenName();
                if (isPrivate)
                    at(member).flags |= JsNodeFlag_Private;
                next();
                expression = member;
            } else if (lex.token == JsToken_LeftBracket) {
                next();
                uint32_t key = parseExpression();
                if (!expect(JsToken_RightBracket, "expected ]"))
                    return kJsNone;
                uint32_t index = node(JsNodeKind_Index);
                at(index).first = expression;
                at(index).second = key;
                at(index).flags |= optional;
                expression = index;
            } else if (lex.token == JsToken_LeftParen && allowCalls) {
                uint32_t line = lex.line;
                RawArray<uint32_t> args{};
                if (!parseArguments(&args)) {
                    args.reset();
                    return kJsNone;
                }
                // A call of the name eval, not optional, is a direct eval: in parentheses, the name is still a
                // reference to eval (ecma262/#sec-function-calls-runtime-semantics-evaluation).
                const JsNode& callee = at(expression);
                bool direct = optional == 0 && callee.kind == JsNodeKind_Identifier &&
                    callee.name == jsNameFromText(heap, "eval");
                uint32_t call = node(JsNodeKind_Call);
                at(call).first = expression;
                at(call).line = line;
                at(call).flags |= optional | (direct ? JsNodeFlag_DirectEval : 0);
                setList(call, args);
                args.reset();
                expression = call;
            } else if (lex.token == JsToken_Template) {
                if (chained)
                    return failNode("an optional chain cannot tag a template");
                expression = parseTaggedTemplate(expression, lex.line);
                if (expression == kJsNone)
                    return kJsNone;
            } else {
                if (!chained)
                    return expression;
                uint32_t chain = node(JsNodeKind_OptionalChain);
                at(chain).first = expression;
                return chain;
            }
        }
    }

    // The FormalParameters (ecma262/#prod-FormalParameters), up to the token `end`: binding elements, and a rest last.
    bool parseParameterList(RawArray<uint32_t>* params, JsNodeFlags* flags, JsToken end) {
        bool outerParameters = context.parameters;
        context.parameters = true;
        while (lex.token != end && !failed) {
            bool rest = eat(JsToken_Ellipsis);
            uint32_t param = rest ? parseBindingTarget() : parseBindingElement();
            if (param == kJsNone)
                return false;
            params->push(param);
            if (rest) {
                *flags |= JsNodeFlag_Rest;
                break;
            }
            if (!eat(JsToken_Comma))
                break;
        }
        context.parameters = outerParameters;
        return !failed;
    }

    // The parameters, after the opening parenthesis.
    bool parseParameters(RawArray<uint32_t>* params, JsNodeFlags* flags) {
        return parseParameterList(params, flags, JsToken_RightParen) && expect(JsToken_RightParen, "expected )");
    }

    // Checks the early errors of a function (ecma262/#sec-function-definitions-static-semantics-early-errors) once its
    // body says whether it is strict: no duplicate parameters unless they are simple and sloppy, no "use strict" with
    // parameters that are not simple, and in strict code no parameter or function name that strict code reserves.
    bool checkFunction(uint32_t function, bool bodyDirective) {
        const JsNode& node = at(function);
        bool simple = (node.flags & JsNodeFlag_Rest) == 0;
        RawArray<uint32_t> names{};
        for (uint32_t i = 0; i < node.listCount; ++i) {
            uint32_t param = tree->lists.data[node.listStart + i];
            simple = simple && at(param).kind == JsNodeKind_Identifier;
            jsBoundNames(tree, param, &names);
        }
        bool functionStrict = (node.flags & JsNodeFlag_Strict) != 0;
        bool ok = true;
        if (bodyDirective && !simple)
            ok = fail("\"use strict\" in a function whose parameters are not simple");
        for (uint32_t i = 0; i < names.count && ok; ++i) {
            uint32_t name = names.data[i];
            if (functionStrict && isStrictReservedName(name))
                ok = fail("a parameter's name is reserved in strict code");
            // A method's and an arrow's parameters are unique, as are any that are not simple or in strict code.
            if (!simple || functionStrict || (node.flags & (JsNodeFlag_Arrow | JsNodeFlag_Method)) != 0) {
                for (uint32_t j = 0; j < i && ok; ++j) {
                    if (names.data[j] == name)
                        ok = fail("a parameter is named twice");
                }
            }
        }
        names.reset();
        if (ok && functionStrict && node.name != kJsNone && isStrictReservedName(node.name))
            ok = fail("a function's name is reserved in strict code");
        return ok;
    }

    // Reads the directive (ecma262/#sec-directive-prologues-and-the-use-strict-directive) at the token if it is one, a
    // string that is a whole statement, and turns strict at "use strict". A legacy escape in an earlier directive is
    // then an error. Returns false once the prologue ends.
    bool directive(bool* legacyEscape, bool* useStrict) {
        if (lex.token != JsToken_String)
            return false;
        LexerState saved = lex;
        PrStringView text = tokenText();
        bool isUseStrict = text == "'use strict'" || text == "\"use strict\"";
        bool legacy = lex.legacyEscape;
        next();
        // The string is the whole statement where a semicolon ends it, or would be inserted after it.
        bool whole = lex.token == JsToken_Semicolon || lex.token == JsToken_RightBrace || lex.token == JsToken_End ||
            (lex.newlineBefore && !continuesExpression(lex.token));
        lex = saved;
        if (!whole)
            return false;
        *legacyEscape = *legacyEscape || legacy;
        if (isUseStrict) {
            if (*legacyEscape)
                return fail("an octal escape before \"use strict\"");
            strict = true;
            *useStrict = true;
        }
        return true;
    }

    // Parses a function's FunctionBody (ecma262/#prod-FunctionBody), with its directives, and returns it. Records a
    // function's or a class's source text, from `start` in the text that is read to the end of the token before the
    // current one.
    void spanFrom(uint32_t index, size_t start) {
        if (index == kJsNone)
            return;
        at(index).sourceStart = uint32_t(start + spanOffset);
        at(index).sourceEnd = uint32_t(lex.previousEnd + spanOffset);
    }

    uint32_t parseFunctionBody(uint32_t function) {
        if (!expect(JsToken_LeftBrace, "expected {"))
            return kJsNone;
        // The strictness of the code around the body, which a directive in it may not change.
        bool outerStrict = strict;
        RawArray<uint32_t> statements{};
        bool directives = true;
        bool legacyEscape = false;
        bool useStrict = false;
        // A function's labels are its own.
        uint32_t outerLabelBase = labelBase;
        labelBase = labels.count;
        while (lex.token != JsToken_RightBrace && lex.token != JsToken_End && !failed) {
            directives = directives && directive(&legacyEscape, &useStrict);
            statements.push(parseStatement());
        }
        labelBase = outerLabelBase;
        if (strict)
            at(function).flags |= JsNodeFlag_Strict;
        checkFunction(function, useStrict);
        uint32_t body = node(JsNodeKind_Block);
        setList(body, statements);
        statements.reset();
        // The token after the body is the code around it, which reads it with its own strictness.
        bool bodyStrict = strict;
        strict = outerStrict;
        expect(JsToken_RightBrace, "expected }");
        strict = bodyStrict;
        return body;
    }

    // Parses a function after `function`, as a declaration if `declaration`, whose source text starts at `start`.
    uint32_t parseFunction(bool declaration, bool async, size_t start) {
        bool generator = eat(JsToken_Star);
        // A declaration's name binds where the declaration is, and an expression's within the function.
        uint32_t name = kJsNone;
        if (declaration) {
            if (lex.token != JsToken_Name || isReserved())
                return failNode("expected a function name");
            name = tokenName();
            next();
        }
        FunctionContext outerContext = context;
        context = {.newTarget = true, .generator = generator, .async = async};
        uint32_t function = parseFunctionInContext(name);
        if (function != kJsNone && generator)
            at(function).flags |= JsNodeFlag_Generator;
        if (function != kJsNone && async)
            at(function).flags |= JsNodeFlag_Async;
        spanFrom(function, start);
        context = outerContext;
        return function;
    }

    // Parses a MethodDefinition (ecma262/#prod-MethodDefinition), an accessor's or a class constructor's, from its
    // parameters' `(`, in `methodContext`. A getter takes no parameter, and a setter one that is not a rest.
    uint32_t parseMethod(JsPropertyKind kind, JsNodeFlags flags, FunctionContext methodContext, size_t start) {
        FunctionContext outerContext = context;
        context = methodContext;
        context.generator = (flags & JsNodeFlag_Generator) != 0;
        context.async = (flags & JsNodeFlag_Async) != 0;
        uint32_t function = node(JsNodeKind_Function);
        at(function).flags |= flags | JsNodeFlag_Method;
        bool ok = expect(JsToken_LeftParen, "expected (");
        bool outerStrict = strict;
        RawArray<uint32_t> params{};
        JsNodeFlags paramFlags = 0;
        ok = ok && parseParameters(&params, &paramFlags);
        if (ok && kind == JsPropertyKind_Getter && params.count != 0)
            ok = fail("a getter takes no parameter");
        if (ok && kind == JsPropertyKind_Setter && (params.count != 1 || (paramFlags & JsNodeFlag_Rest) != 0))
            ok = fail("a setter takes one parameter");
        setList(function, params);
        params.reset();
        at(function).flags |= paramFlags;
        if (ok) {
            ++functionDepth;
            uint32_t body = parseFunctionBody(function);
            --functionDepth;
            at(function).first = body;
        }
        spanFrom(function, start);
        strict = outerStrict;
        context = outerContext;
        return ok ? function : kJsNone;
    }

    // Parses a function after its name, a declaration's, or for an expression, after `function`, where it may have one.
    uint32_t parseFunctionInContext(uint32_t name) {
        uint32_t function = node(JsNodeKind_Function);
        at(function).name = name;
        if (name == kJsNone && lex.token == JsToken_Name && !isReserved()) {
            at(function).name = tokenName();
            next();
        }
        if (!expect(JsToken_LeftParen, "expected ("))
            return kJsNone;
        bool outerStrict = strict;
        RawArray<uint32_t> params{};
        JsNodeFlags flags = 0;
        if (!parseParameters(&params, &flags)) {
            params.reset();
            return kJsNone;
        }
        setList(function, params);
        params.reset();
        at(function).flags |= flags;
        ++functionDepth;
        uint32_t body = parseFunctionBody(function);
        --functionDepth;
        at(function).first = body;
        strict = outerStrict;
        return function;
    }

    // Reads NewTarget (ecma262/#prod-NewTarget) after its `new`, where a function that is not an arrow encloses it.
    uint32_t parseNewTarget() {
        next();
        if (!isName("target"))
            return failNode("expected new.target");
        if (!context.newTarget)
            return failNode("new.target outside a function");
        next();
        return node(JsNodeKind_NewTarget);
    }

    // Reads super: a SuperCall (ecma262/#prod-SuperCall) in a derived constructor, or a SuperProperty
    // (ecma262/#prod-SuperProperty) of the home object's prototype in a method.
    uint32_t parseSuper() {
        next();
        if (lex.token == JsToken_LeftParen) {
            if (!context.superCall)
                return failNode("super() outside a derived class's constructor");
            uint32_t call = node(JsNodeKind_SuperCall);
            RawArray<uint32_t> args{};
            if (!parseArguments(&args)) {
                args.reset();
                return kJsNone;
            }
            setList(call, args);
            args.reset();
            return call;
        }
        if (lex.token != JsToken_Dot && lex.token != JsToken_LeftBracket)
            return failNode("super is a call or a property");
        if (!context.superProperty)
            return failNode("super's property outside a method");
        return node(JsNodeKind_Super);
    }

    // Returns true if a property's key, which is not computed, is `word`, written as a name or a string.
    bool isKeyNamed(uint32_t property, uint32_t key, PrStringView word) {
        if ((at(property).flags & JsNodeFlag_Computed) != 0)
            return false;
        if (at(key).kind == JsNodeKind_Identifier)
            return at(key).name == jsNameFromText(heap, word);
        if (at(key).kind != JsNodeKind_String)
            return false;
        return stringText(at(key).string) == word;
    }

    // Parses a class (ecma262/#prod-ClassDeclaration) after `class`, as a declaration if `declaration`. Its code is
    // strict.
    uint32_t parseClass(bool declaration) {
        size_t start = lex.tokenStart;
        next();
        bool outerStrict = strict;
        strict = true;
        uint32_t cls = node(JsNodeKind_Class);
        if (lex.token == JsToken_Name && !isName("extends")) {
            if (isReserved()) {
                strict = outerStrict;
                return failNode("a class's name is reserved");
            }
            at(cls).name = tokenName();
            next();
        } else if (declaration) {
            strict = outerStrict;
            return failNode("expected a class name");
        }
        bool derived = false;
        if (isName("extends")) {
            next();
            derived = true;
            uint32_t heritage = parseLeftHandSide();
            at(cls).first = heritage;
        }
        RawArray<uint32_t> elements{};
        uint32_t constructor = kJsNone;
        privateScopes.push({});
        bool ok = expect(JsToken_LeftBrace, "expected {");
        while (ok && !failed && lex.token != JsToken_RightBrace) {
            if (eat(JsToken_Semicolon))
                continue;
            ok = parseClassElement(derived, &elements, &constructor);
        }
        // The token after the class is the code around it, which reads it with its own strictness.
        strict = outerStrict;
        ok = ok && expect(JsToken_RightBrace, "expected }");
        ok = endPrivateScope() && ok;
        setList(cls, elements);
        elements.reset();
        at(cls).second = constructor;
        if (derived)
            at(cls).flags |= JsNodeFlag_Derived;
        spanFrom(cls, start);
        return ok ? cls : kJsNone;
    }

    // A ClassElement (ecma262/#prod-ClassElement).
    bool parseClassElement(bool derived, RawArray<uint32_t>* elements, uint32_t* constructor) {
        uint32_t property = node(JsNodeKind_Property);
        // `static` is a modifier unless it is the element's own name.
        bool isStatic = false;
        if (isName("static")) {
            LexerState saved = lex;
            next();
            isStatic = lex.token != JsToken_LeftParen && lex.token != JsToken_Assign &&
                lex.token != JsToken_Semicolon && lex.token != JsToken_RightBrace;
            if (!isStatic)
                lex = saved;
        }
        if (isStatic)
            at(property).flags |= JsNodeFlag_Static;
        if (isStatic && lex.token == JsToken_LeftBrace) {
            // A static block: a method of the class with no parameters, which runs once.
            FunctionContext outerContext = context;
            context = {.superProperty = true, .newTarget = true, .fieldInitializer = true, .awaitReserved = true};
            uint32_t outerStaticBlock = staticBlockDepth;
            staticBlockDepth = ++functionDepth;
            uint32_t function = node(JsNodeKind_Function);
            at(function).flags |= JsNodeFlag_Method;
            uint32_t body = parseFunctionBody(function);
            at(function).first = body;
            --functionDepth;
            staticBlockDepth = outerStaticBlock;
            context = outerContext;
            at(property).op = JsPropertyKind_StaticBlock;
            at(property).second = function;
            elements->push(property);
            return !failed;
        }
        size_t start = lex.tokenStart;
        uint16_t kind = JsPropertyKind_Value;
        if (isName("get") || isName("set")) {
            LexerState saved = lex;
            bool getter = isName("get");
            next();
            // An accessor's name follows, and no star: before one, get or set is a field's name.
            if (lex.token != JsToken_LeftParen && lex.token != JsToken_Assign && lex.token != JsToken_Semicolon &&
                    lex.token != JsToken_RightBrace && lex.token != JsToken_Star)
                kind = getter ? JsPropertyKind_Getter : JsPropertyKind_Setter;
            else
                lex = saved;
        }
        bool async = false;
        if (kind == JsPropertyKind_Value && isName("async")) {
            LexerState saved = lex;
            next();
            async = lex.token != JsToken_LeftParen && lex.token != JsToken_Assign && lex.token != JsToken_Semicolon &&
                lex.token != JsToken_RightBrace && !lex.newlineBefore;
            if (!async)
                lex = saved;
        }
        bool generator = kind == JsPropertyKind_Value && eat(JsToken_Star);
        uint32_t key = kJsNone;
        if (lex.token == JsToken_PrivateName) {
            // A private element: its key is the private name, which the class's scope binds.
            key = node(JsNodeKind_Identifier);
            at(key).name = lex.name;
            at(property).flags |= JsNodeFlag_Private;
            next();
            uint8_t declared = uint8_t(kind);
            if (kind == JsPropertyKind_Value && lex.token != JsToken_LeftParen)
                declared = JsPropertyKind_Field;
            if (!declarePrivate(at(key).name, declared, isStatic))
                return false;
        } else {
            key = parsePropertyKey(property);
        }
        if (key == kJsNone)
            return false;
        at(property).first = key;
        if ((generator || async) && lex.token != JsToken_LeftParen)
            return fail("expected (");
        if (kind != JsPropertyKind_Value || lex.token == JsToken_LeftParen) {
            bool isConstructor = !isStatic && (at(property).flags & JsNodeFlag_Private) == 0 &&
                isKeyNamed(property, key, "constructor");
            if (isConstructor && kind != JsPropertyKind_Value)
                return fail("a class's constructor cannot be an accessor");
            if (isConstructor && (generator || async))
                return fail("a class's constructor cannot be a generator or async");
            if (isStatic && isKeyNamed(property, key, "prototype"))
                return fail("a class cannot have a static method named prototype");
            JsNodeFlags flags = (generator ? JsNodeFlag_Generator : 0) | (async ? JsNodeFlag_Async : 0);
            FunctionContext methodContext = {.superProperty = true, .newTarget = true};
            if (isConstructor) {
                flags = JsNodeFlag_ClassConstructor | (derived ? JsNodeFlag_Derived : 0);
                methodContext.superCall = derived;
            }
            uint32_t function = parseMethod(JsPropertyKind(kind), flags, methodContext, start);
            if (function == kJsNone)
                return false;
            if (isConstructor) {
                if (*constructor != kJsNone)
                    return fail("a class has more than one constructor");
                *constructor = function;
                return true;
            }
            at(property).op = kind;
            at(property).second = function;
            elements->push(property);
            return true;
        }
        // A field, whose initializer is a method of its own.
        if (isKeyNamed(property, key, "constructor") || (isStatic && isKeyNamed(property, key, "prototype")))
            return fail("a class's field cannot have that name");
        at(property).op = JsPropertyKind_Field;
        if (eat(JsToken_Assign)) {
            FunctionContext outerContext = context;
            context = {.superProperty = true, .newTarget = true, .fieldInitializer = true};
            uint32_t function = node(JsNodeKind_Function);
            at(function).flags |= JsNodeFlag_Method | JsNodeFlag_Concise | JsNodeFlag_Strict;
            uint32_t value = parseAssignment();
            at(function).first = value;
            context = outerContext;
            at(property).second = function;
        }
        elements->push(property);
        return semicolon();
    }

    // Returns true if a property's key is __proto__, written as a name or a string and not computed.
    bool isProtoKey(uint32_t property, uint32_t key) {
        if ((at(property).flags & JsNodeFlag_Computed) != 0)
            return false;
        if (at(key).kind == JsNodeKind_Identifier)
            return at(key).name == jsNameFromText(heap, "__proto__");
        if (at(key).kind != JsNodeKind_String)
            return false;
        return stringText(at(key).string) == "__proto__";
    }

    // An ObjectLiteral (ecma262/#prod-ObjectLiteral).
    uint32_t parseObject() {
        next();
        RawArray<uint32_t> properties{};
        while (lex.token != JsToken_RightBrace && !failed) {
            if (lex.token == JsToken_Ellipsis) {
                uint32_t spread = parseSpread();
                properties.push(spread);
                if (!eat(JsToken_Comma))
                    break;
                if (spread != kJsNone)
                    at(spread).flags |= JsNodeFlag_FollowedByComma;
                continue;
            }
            uint32_t property = node(JsNodeKind_Property);
            size_t start = lex.tokenStart;
            uint16_t kind = JsPropertyKind_Value;
            bool async = false;
            if (isName("async")) {
                LexerState saved = lex;
                next();
                async = lex.token != JsToken_Colon && lex.token != JsToken_LeftParen && lex.token != JsToken_Comma &&
                    lex.token != JsToken_RightBrace && lex.token != JsToken_Assign && !lex.newlineBefore;
                if (!async)
                    lex = saved;
            }
            bool generator = eat(JsToken_Star);
            // After async or a star, get and set are a method's name, as no accessor is async or a generator.
            if (!generator && !async && (isName("get") || isName("set"))) {
                LexerState saved = lex;
                bool getter = isName("get");
                next();
                if (lex.token != JsToken_Colon && lex.token != JsToken_LeftParen && lex.token != JsToken_Comma &&
                        lex.token != JsToken_RightBrace) {
                    kind = getter ? JsPropertyKind_Getter : JsPropertyKind_Setter;
                } else {
                    lex = saved;
                }
            }
            at(property).op = kind;
            bool shorthandReserved = isReserved() && lex.token != JsToken_String && lex.token != JsToken_Number &&
                lex.token != JsToken_BigInt && lex.token != JsToken_LeftBracket;
            uint32_t key = parsePropertyKey(property);
            if (key == kJsNone && failed)
                break;
            at(property).first = key;
            if ((generator || async) && lex.token != JsToken_LeftParen) {
                fail("expected (");
                break;
            }
            if (kind != JsPropertyKind_Value || lex.token == JsToken_LeftParen) {
                // A method, a getter or a setter, whose home object is the literal's object.
                JsNodeFlags flags = (generator ? JsNodeFlag_Generator : 0) | (async ? JsNodeFlag_Async : 0);
                uint32_t function = parseMethod(JsPropertyKind(kind), flags, {.superProperty = true, .newTarget = true}, start);
                if (function == kJsNone)
                    break;
                at(property).second = function;
            } else if (eat(JsToken_Colon)) {
                // A literal sets its prototype once, which the compiler checks, as a pattern may name __proto__ twice.
                if (isProtoKey(property, key))
                    at(property).op = JsPropertyKind_Proto;
                uint32_t value = parseAssignment();
                at(property).second = value;
            } else if (at(key).kind == JsNodeKind_Identifier && (at(property).flags & JsNodeFlag_Computed) == 0) {
                // Shorthand: `{name}`, a reference to the name, which must not be reserved.
                if (shorthandReserved) {
                    fail("a reserved word cannot be a shorthand property");
                    break;
                }
                uint32_t value = node(JsNodeKind_Identifier);
                at(value).name = at(key).name;
                // `{name = value}` is a pattern's, and the compiler rejects it in a literal that stays one.
                if (eat(JsToken_Assign))
                    value = defaultOf(value);
                at(property).second = value;
                at(property).flags |= JsNodeFlag_Shorthand;
            } else {
                fail("expected :");
                break;
            }
            properties.push(property);
            if (!eat(JsToken_Comma))
                break;
        }
        uint32_t object = node(JsNodeKind_Object);
        setList(object, properties);
        properties.reset();
        expect(JsToken_RightBrace, "expected }");
        return object;
    }

    // Parses a PropertyName (ecma262/#prod-PropertyName): a name, a string, a number, or a computed key.
    uint32_t parsePropertyKey(uint32_t property) {
        uint32_t key = kJsNone;
        if (lex.token == JsToken_Name || lex.token >= JsToken_Typeof) {
            key = node(JsNodeKind_Identifier);
            at(key).name = tokenName();
            next();
        } else if (lex.token == JsToken_String) {
            key = node(JsNodeKind_String);
            at(key).string = lex.string;
            next();
        } else if (lex.token == JsToken_Number) {
            key = node(JsNodeKind_Number);
            at(key).number = lex.number;
            next();
        } else if (lex.token == JsToken_BigInt) {
            // A BigInt names the property by its decimal string.
            PrTextBuffer decimal = {};
            jsBigIntDigitsToDecimal(stringText(lex.string), lex.op, &decimal);
            key = node(JsNodeKind_String);
            at(key).string = addText(prTextBufferView(&decimal));
            prTextBufferReset(&decimal);
            next();
        } else if (eat(JsToken_LeftBracket)) {
            key = parseAssignment();
            at(property).flags |= JsNodeFlag_Computed;
            expect(JsToken_RightBracket, "expected ]");
        } else {
            fail("expected a property name");
        }
        return key;
    }

    // A tagged template, as a call of the tag with the template object, which holds each part's cooked and raw strings,
    // and then the value of each substitution.
    uint32_t parseTaggedTemplate(uint32_t tag, uint32_t line) {
        RawArray<uint32_t> strings{};
        RawArray<uint32_t> args{};
        uint32_t object = node(JsNodeKind_TemplateObject);
        args.push(object);
        for (;;) {
            uint32_t cooked = node(JsNodeKind_String);
            at(cooked).string = lex.string;
            uint32_t raw = node(JsNodeKind_String);
            at(raw).string = lex.raw;
            strings.push(cooked);
            strings.push(raw);
            bool last = lex.op == 1;
            next();
            if (last)
                break;
            args.push(parseExpression());
            if (lex.token != JsToken_RightBrace) {
                fail("expected } in template");
                break;
            }
            readTemplatePart();
            if (failed)
                break;
        }
        setList(object, strings);
        strings.reset();
        uint32_t call = node(JsNodeKind_Call);
        at(call).first = tag;
        at(call).line = line;
        setList(call, args);
        args.reset();
        return failed ? kJsNone : call;
    }

    // A TemplateLiteral (ecma262/#prod-TemplateLiteral).
    uint32_t parseTemplate() {
        RawArray<uint32_t> parts{};
        for (;;) {
            if (lex.string == kJsNone) {
                fail("a template's escape is malformed");
                break;
            }
            uint32_t part = node(JsNodeKind_String);
            at(part).string = lex.string;
            parts.push(part);
            bool last = lex.op == 1;
            if (last) {
                next();
                break;
            }
            next();
            parts.push(parseExpression());
            if (lex.token != JsToken_RightBrace) {
                fail("expected } in template");
                break;
            }
            readTemplatePart();
            if (failed)
                break;
        }
        uint32_t templateNode = node(JsNodeKind_Template);
        setList(templateNode, parts);
        parts.reset();
        return templateNode;
    }

    // Reads a RegularExpressionLiteral (ecma262/#prod-RegularExpressionLiteral) from the `/` that the lexer read as
    // division, where an expression begins: its body up to a `/` outside a class, and its flags. The pattern is checked
    // as the literal is read, as an early error.
    uint32_t parseRegExp() {
        size_t i = lex.tokenStart + 1;
        bool inClass = false;
        for (;; ++i) {
            if (i >= source.size)
                return failNode("unterminated regular expression");
            uint32_t size = 0;
            uint32_t c = codePoint(i, &size);
            if (jsIsLineTerminator(c))
                return failNode("unterminated regular expression");
            if (c == '\\') {
                // The escaped code point, whose bytes the loop steps past.
                ++i;
                if (i >= source.size || jsIsLineTerminator(codePoint(i, &size)))
                    return failNode("unterminated regular expression");
                i += size - 1;
                continue;
            }
            if (c == '[') {
                inClass = true;
            } else if (c == ']') {
                inClass = false;
            } else if (c == '/' && !inClass) {
                break;
            }
            i += size - 1;
        }
        PrStringView body = {source.data + lex.tokenStart + 1, i - lex.tokenStart - 1};
        size_t flagsStart = ++i;
        while (i < source.size) {
            uint32_t size = 0;
            uint32_t c = codePoint(i, &size);
            if (c == '\\')
                return failNode("an escape in a regular expression's flags");
            if (!isIdentifierPart(c))
                break;
            i += size;
        }
        JsRegExpFlags flags = 0;
        if (!jsRegExpParseFlags({source.data + flagsStart, i - flagsStart}, &flags))
            return failNode("invalid flags of a regular expression");
        PrRegex* regex = nullptr;
        PrStatus status = jsRegExpCompile(body, flags, &regex);
        if (status == PrStatus_NotSupported)
            return failNode("the regular expression uses what the engine does not read");
        if (status != PrStatus_Ok)
            return failNode("invalid regular expression");
        uint32_t literal = node(JsNodeKind_RegExp);
        JsStringBuilder units{};
        for (size_t at = 0; at < body.size;) {
            uint32_t value = 0;
            at += prWtf8Decode(body, at, &value);
            units.appendCodePoint(value);
        }
        at(literal).string = addString(units);
        at(literal).op = flags;
        at(literal).number = tree->regexes.count;
        tree->regexes.push(regex);
        units.reset();
        lex.at = i;
        next();
        return literal;
    }

    // A PrimaryExpression (ecma262/#prod-PrimaryExpression).
    uint32_t parsePrimary() {
        // A class's heritage is a left-hand side, which may be a class again: class A extends class extends ...
        // recurses here, as every primary that nests does.
        if (jsStackPassed(heap))
            return failTooDeep();
        switch (lex.token) {
            case JsToken_Number: {
                uint32_t number = node(JsNodeKind_Number);
                at(number).number = lex.number;
                next();
                return number;
            }
            case JsToken_BigInt: {
                uint32_t bigint = node(JsNodeKind_BigInt);
                at(bigint).string = lex.string;
                at(bigint).op = lex.op;
                next();
                return bigint;
            }
            case JsToken_String: {
                uint32_t string = node(JsNodeKind_String);
                at(string).string = lex.string;
                next();
                return string;
            }
            case JsToken_Template:
                return parseTemplate();
            case JsToken_LeftParen: {
                next();
                uint32_t expression = parseExpression();
                expect(JsToken_RightParen, "expected )");
                if (expression != kJsNone)
                    at(expression).flags |= JsNodeFlag_Parenthesized;
                return expression;
            }
            case JsToken_LeftBracket: {
                next();
                RawArray<uint32_t> elements{};
                while (lex.token != JsToken_RightBracket && !failed) {
                    if (lex.token == JsToken_Comma) {
                        next();
                        elements.push(kJsNone);
                        continue;
                    }
                    uint32_t element = lex.token == JsToken_Ellipsis ? parseSpread() : parseAssignment();
                    elements.push(element);
                    if (lex.token != JsToken_RightBracket) {
                        if (!expect(JsToken_Comma, "expected , or ]"))
                            break;
                        if (element != kJsNone)
                            at(element).flags |= JsNodeFlag_FollowedByComma;
                    }
                }
                uint32_t array = node(JsNodeKind_Array);
                setList(array, elements);
                elements.reset();
                expect(JsToken_RightBracket, "expected ]");
                return array;
            }
            case JsToken_LeftBrace:
                return parseObject();
            case JsToken_PrivateName: {
                // `#name in object`, whose `in` the binary operators read.
                uint32_t name = lex.name;
                if (!referencePrivate(name))
                    return kJsNone;
                next();
                if (lex.token != JsToken_In)
                    return failNode("a private name stands only before in");
                uint32_t privateName = node(JsNodeKind_PrivateName);
                at(privateName).name = name;
                return privateName;
            }
            case JsToken_Slash:
            case JsToken_SlashAssign:
                return parseRegExp();
            case JsToken_Name: {
                if (isName("function")) {
                    size_t start = lex.tokenStart;
                    next();
                    return parseFunction(false, false, start);
                }
                bool asyncArrow = false;
                if (asyncAhead(&asyncArrow) && !asyncArrow) {
                    size_t start = lex.tokenStart;
                    next();
                    next();
                    return parseFunction(false, true, start);
                }
                if (isName("this")) {
                    next();
                    return node(JsNodeKind_This);
                }
                if (isName("null")) {
                    next();
                    return node(JsNodeKind_Null);
                }
                if (isName("true")) {
                    next();
                    return node(JsNodeKind_True);
                }
                if (isName("false")) {
                    next();
                    return node(JsNodeKind_False);
                }
                if (isName("class"))
                    return parseClass(false);
                if (isName("super"))
                    return parseSuper();
                if (isName("import") && aheadIs(JsToken_Dot))
                    return parseImportMeta();
                if (isReserved()) {
                    fail("unexpected reserved word");
                    return kJsNone;
                }
                // arguments, as its escapes may also write it.
                if (context.fieldInitializer && tokenName() == jsNameFromText(heap, "arguments")) {
                    fail("a class's field initializer cannot read arguments");
                    return kJsNone;
                }
                uint32_t identifier = node(JsNodeKind_Identifier);
                at(identifier).name = tokenName();
                next();
                return identifier;
            }
            default:
                fail("unexpected token");
                return kJsNone;
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Statements

    // The bindings of a VariableStatement (ecma262/#prod-VariableStatement) or a LexicalDeclaration
    // (ecma262/#prod-LexicalDeclaration), by `declaration`. Returns true if a binding target binds the name let.
    bool bindsLet(uint32_t target) {
        RawArray<uint32_t> names{};
        jsBoundNames(tree, target, &names);
        uint32_t let = jsNameFromText(heap, "let");
        bool binds = false;
        for (uint32_t i = 0; i < names.count && !binds; ++i)
            binds = names.data[i] == let;
        names.reset();
        return binds;
    }

    uint32_t parseVar(JsDeclaration declaration, bool allowIn) {
        uint32_t var = node(JsNodeKind_Var);
        at(var).op = declaration;
        RawArray<uint32_t> declarators{};
        for (;;) {
            uint32_t line = lex.line;
            uint32_t target = parseBindingTarget();
            if (target == kJsNone)
                break;
            if (isUsing(declaration)) {
                if (at(target).kind != JsNodeKind_Identifier) {
                    fail("a using declaration binds a name");
                    break;
                }
                if (at(target).name == jsNameFromText(heap, "let")) {
                    fail("a using declaration cannot bind let");
                    break;
                }
                if (lex.token != JsToken_Assign && (allowIn || !isName("of"))) {
                    fail("a using declaration needs a value");
                    break;
                }
            }
            // A lexical declaration cannot bind let
            // (ecma262/#sec-let-and-const-declarations-static-semantics-early-errors).
            if (declaration != JsDeclaration_Var && bindsLet(target)) {
                fail("a lexical declaration cannot bind let");
                break;
            }
            uint32_t declarator = node(JsNodeKind_Declarator);
            at(declarator).line = line;
            at(declarator).first = target;
            if (eat(JsToken_Assign)) {
                uint32_t value = parseAssignment(allowIn);
                at(declarator).second = value;
            } else if (jsIsPattern(tree, target) && (allowIn || (lex.token != JsToken_In && !isName("of")))) {
                // A pattern destructures its value, which only a for-in's or a for-of's head may leave out.
                fail("a destructuring declaration needs a value");
                break;
            }
            declarators.push(declarator);
            if (!eat(JsToken_Comma))
                break;
        }
        setList(var, declarators);
        declarators.reset();
        return var;
    }

    // A Block (ecma262/#prod-Block).
    uint32_t parseBlock() {
        uint32_t block = node(JsNodeKind_Block);
        next();
        RawArray<uint32_t> statements{};
        while (lex.token != JsToken_RightBrace && lex.token != JsToken_End && !failed)
            statements.push(parseStatement());
        setList(block, statements);
        statements.reset();
        expect(JsToken_RightBrace, "expected }");
        return block;
    }

    // Returns true if the name after a using is the binding of a using declaration: a name on the same line. In a for
    // head, a using declaration of `of` takes a value, since `for (using of` begins a for-of loop of the name `using`
    // (ecma262/#prod-ForInOfStatement), and an await using declaration of `of` may begin a for-of loop.
    bool usingBindingAhead(bool forHead, bool await) {
        if (lex.token != JsToken_Name || lex.newlineBefore)
            return false;
        if (!forHead || !isName("of"))
            return true;
        next();
        return lex.token == JsToken_Assign || (await && isName("of"));
    }

    // Returns the declaration that the current token begins, or Var if it begins none. A for head (`forHead`) reads
    // `using of` as for-of's.
    bool lexicalAhead(JsDeclaration* declaration, bool forHead = false) {
        if (isName("using")) {
            LexerState saved = lex;
            next();
            bool declares = usingBindingAhead(forHead, false);
            lex = saved;
            if (declares) {
                *declaration = JsDeclaration_Using;
                return true;
            }
        }
        if (context.async && isName("await")) {
            LexerState saved = lex;
            next();
            bool declares = isName("using") && !lex.newlineBefore;
            if (declares) {
                next();
                declares = usingBindingAhead(forHead, true);
            }
            lex = saved;
            if (declares) {
                *declaration = JsDeclaration_AwaitUsing;
                return true;
            }
        }
        if (isName("const")) {
            *declaration = JsDeclaration_Const;
            return true;
        }
        if (isName("let")) {
            LexerState saved = lex;
            next();
            bool lexical = lex.token == JsToken_Name || lex.token == JsToken_LeftBracket ||
                lex.token == JsToken_LeftBrace;
            lex = saved;
            if (lexical) {
                *declaration = JsDeclaration_Let;
                return true;
            }
        }
        return false;
    }

    // Skips the keywords of a declaration that lexicalAhead found: two for an await using declaration, which awaits at
    // a module's top level.
    void skipDeclaration(JsDeclaration declaration) {
        next();
        if (declaration == JsDeclaration_AwaitUsing) {
            next();
            if (module && functionDepth == 0)
                topLevelAwait = true;
        }
    }

    // A ForStatement (ecma262/#prod-ForStatement) or a ForInOfStatement (ecma262/#prod-ForInOfStatement) after `for`,
    // whose `for await` of an async function iterates asynchronously.
    uint32_t parseFor() {
        uint32_t line = lex.line;
        next();
        bool await = context.async && isName("await");
        if (await)
            next();
        if (await && module && functionDepth == 0)
            topLevelAwait = true;
        if (!expect(JsToken_LeftParen, "expected ("))
            return kJsNone;
        uint32_t init = kJsNone;
        JsDeclaration declaration = JsDeclaration_Var;
        if (lex.token == JsToken_Semicolon) {
        } else if (isName("var")) {
            next();
            init = parseVar(JsDeclaration_Var, false);
        } else if (lexicalAhead(&declaration, true)) {
            skipDeclaration(declaration);
            init = parseVar(declaration, false);
        } else {
            // A for-of's head cannot begin with async of, which an arrow's head also begins with, nor with let, which a
            // declaration begins with.
            bool asyncHead = isName("async");
            bool letHead = isName("let");
            init = parseExpression(false);
            if (!await && asyncHead && isName("of") && init != kJsNone && at(init).kind == JsNodeKind_Identifier &&
                    (at(init).flags & JsNodeFlag_Parenthesized) == 0)
                return failNode("a for-of loop's head cannot begin with async of");
            if (letHead && isName("of"))
                return failNode("a for-of loop's head cannot begin with let");
        }
        if (failed)
            return kJsNone;
        if (await && !isName("of"))
            return failNode("for await iterates with of");
        if (lex.token == JsToken_In || isName("of")) {
            bool of = lex.token != JsToken_In;
            if (init != kJsNone && at(init).kind == JsNodeKind_Var) {
                if (at(init).listCount != 1)
                    return failNode("a for-in or for-of loop declares one variable");
                if (!of && isUsing(JsDeclaration(at(init).op)))
                    return failNode("a for-in loop's declaration cannot be a using declaration");
                // Annex B lets a sloppy for-in's var of a name have an initializer, and nothing else may.
                const JsNode& declarator = at(tree->lists.data[at(init).listStart]);
                bool initialized = declarator.second != kJsNone;
                if (initialized && (of || strict || at(init).op != JsDeclaration_Var ||
                        at(declarator.first).kind != JsNodeKind_Identifier))
                    return failNode("a for-in or for-of loop's declaration has no initializer");
            } else if (init != kJsNone && !toTarget(init, true)) {
                return kJsNone;
            }
            next();
            uint32_t object = of ? parseAssignment() : parseExpression();
            if (!expect(JsToken_RightParen, "expected )"))
                return kJsNone;
            uint32_t loop = node(of ? JsNodeKind_ForOf : JsNodeKind_ForIn);
            at(loop).line = line;
            if (await)
                at(loop).flags |= JsNodeFlag_Async;
            at(loop).first = init;
            at(loop).second = object;
            uint32_t body = parseSubStatement();
            at(loop).fourth = body;
            return loop;
        }
        if (!expect(JsToken_Semicolon, "expected ;"))
            return kJsNone;
        uint32_t test = lex.token == JsToken_Semicolon ? kJsNone : parseExpression();
        if (!expect(JsToken_Semicolon, "expected ;"))
            return kJsNone;
        uint32_t update = lex.token == JsToken_RightParen ? kJsNone : parseExpression();
        if (!expect(JsToken_RightParen, "expected )"))
            return kJsNone;
        uint32_t loop = node(JsNodeKind_For);
        at(loop).line = line;
        at(loop).first = init;
        at(loop).second = test;
        at(loop).third = update;
        uint32_t body = parseSubStatement();
        at(loop).fourth = body;
        return loop;
    }

    // Where a statement stands that is the body of another: an if's clause, which in sloppy code may be a function
    // declaration as if a block held it (ecma262/#sec-functiondeclarations-in-ifstatement-statement-clauses), a label's
    // item, which in sloppy code may be one as it is (ecma262/#sec-labelled-function-declarations), or any other body,
    // which may be no declaration.
    enum {
        SubStatement_Body,
        SubStatement_IfClause,
        SubStatement_Label,
    };
    typedef uint8_t SubStatement;

    // Returns true if a statement is a function declaration that labels hold, which IsLabelledFunction
    // (ecma262/#sec-islabelledfunction) finds.
    bool isLabelledFunction(uint32_t statement) {
        bool labelled = false;
        while (statement != kJsNone && at(statement).kind == JsNodeKind_Labeled) {
            labelled = true;
            statement = at(statement).first;
        }
        return labelled && statement != kJsNone && at(statement).kind == JsNodeKind_FunctionDecl;
    }

    // Parses the body of a statement, where a declaration cannot stand but the functions that `where` allows.
    uint32_t parseSubStatement(SubStatement where = SubStatement_Body) {
        if (lex.token == JsToken_Name) {
            if (isName("let")) {
                LexerState saved = lex;
                next();
                JsToken following = lex.token;
                bool newline = lex.newlineBefore;
                lex = saved;
                if (following == JsToken_LeftBracket)
                    return failNode("let [ cannot begin an expression statement");
                // A let that a name or a brace follows on its line begins a declaration, and on the next line, let is a
                // name that a semicolon ends.
                if (!newline && (following == JsToken_Name || following == JsToken_LeftBrace))
                    return failNode("a lexical declaration cannot be the body of a statement");
                if (newline)
                    return parseExpressionStatement();
            }
            JsDeclaration declaration = JsDeclaration_Var;
            if (!isName("let") && lexicalAhead(&declaration))
                return failNode("a lexical declaration cannot be the body of a statement");
            if (isName("async") && aheadIs(JsToken_Name)) {
                LexerState saved = lex;
                next();
                bool function = isName("function") && !lex.newlineBefore;
                lex = saved;
                if (function)
                    return failNode("an async function declaration cannot be the body of a statement");
            }
            if (isName("function")) {
                if (strict || where == SubStatement_Body || aheadIs(JsToken_Star))
                    return failNode("a function declaration cannot be the body of a statement");
                if (where == SubStatement_IfClause) {
                    uint32_t block = node(JsNodeKind_Block);
                    RawArray<uint32_t> statements{};
                    statements.push(parseStatement());
                    setList(block, statements);
                    statements.reset();
                    return block;
                }
            }
            if (isName("class"))
                return failNode("a class declaration cannot be the body of a statement");
        }
        uint32_t statement = parseStatement();
        if (where != SubStatement_Label && isLabelledFunction(statement))
            return failNode("a labelled function cannot be the body of a statement");
        return statement;
    }

    // A Statement (ecma262/#prod-Statement), or a declaration where one can stand.
    uint32_t parseStatement() {
        if (failed)
            return kJsNone;
        if (jsStackPassed(heap))
            return failTooDeep();
        ++statementDepth;
        uint32_t statement = parseStatementHere();
        --statementDepth;
        return statement;
    }

    uint32_t parseStatementHere() {
        uint32_t line = lex.line;
        switch (lex.token) {
            case JsToken_LeftBrace:
                return parseBlock();
            case JsToken_Semicolon:
                next();
                return node(JsNodeKind_Empty);
            default:
                break;
        }
        JsDeclaration declaration = JsDeclaration_Var;
        if (lex.token == JsToken_Name) {
            if (isName("var")) {
                next();
                uint32_t var = parseVar(JsDeclaration_Var, true);
                semicolon();
                return var;
            }
            if (lexicalAhead(&declaration)) {
                // A using declaration needs a scope that disposes of it: no script's or eval's top level, nor a case
                // clause's statements.
                if (isUsing(declaration) && ((!module && functionDepth == 0 && statementDepth == 1) ||
                        statementDepth == caseDepth))
                    return failNode("a using declaration cannot be here");
                skipDeclaration(declaration);
                uint32_t var = parseVar(declaration, true);
                semicolon();
                return var;
            }
            bool asyncArrow = false;
            if (asyncAhead(&asyncArrow) && !asyncArrow) {
                size_t start = lex.tokenStart;
                next();
                next();
                uint32_t function = parseFunction(true, true, start);
                uint32_t declarationNode = node(JsNodeKind_FunctionDecl);
                at(declarationNode).first = function;
                return declarationNode;
            }
            if (isName("function")) {
                size_t start = lex.tokenStart;
                next();
                uint32_t function = parseFunction(true, false, start);
                uint32_t declarationNode = node(JsNodeKind_FunctionDecl);
                at(declarationNode).first = function;
                return declarationNode;
            }
            if (isName("return")) {
                if (functionDepth == 0 || functionDepth == staticBlockDepth)
                    return failNode("return outside a function");
                next();
                uint32_t statement = node(JsNodeKind_Return);
                at(statement).line = line;
                if (lex.token != JsToken_Semicolon && lex.token != JsToken_RightBrace && lex.token != JsToken_End &&
                        !lex.newlineBefore) {
                    uint32_t value = parseExpression();
                    at(statement).first = value;
                }
                semicolon();
                return statement;
            }
            if (isName("if")) {
                next();
                if (!expect(JsToken_LeftParen, "expected ("))
                    return kJsNone;
                uint32_t statement = node(JsNodeKind_If);
                uint32_t test = parseExpression();
                at(statement).first = test;
                if (!expect(JsToken_RightParen, "expected )"))
                    return kJsNone;
                uint32_t consequent = parseSubStatement(SubStatement_IfClause);
                at(statement).second = consequent;
                if (isName("else")) {
                    next();
                    uint32_t alternate = parseSubStatement(SubStatement_IfClause);
                    at(statement).third = alternate;
                }
                return statement;
            }
            if (isName("for"))
                return parseFor();
            if (isName("while")) {
                next();
                if (!expect(JsToken_LeftParen, "expected ("))
                    return kJsNone;
                uint32_t statement = node(JsNodeKind_While);
                uint32_t test = parseExpression();
                at(statement).first = test;
                if (!expect(JsToken_RightParen, "expected )"))
                    return kJsNone;
                uint32_t body = parseSubStatement();
                at(statement).fourth = body;
                return statement;
            }
            if (isName("do")) {
                next();
                uint32_t statement = node(JsNodeKind_DoWhile);
                uint32_t body = parseSubStatement();
                at(statement).fourth = body;
                if (!isName("while"))
                    return failNode("expected while");
                next();
                if (!expect(JsToken_LeftParen, "expected ("))
                    return kJsNone;
                uint32_t test = parseExpression();
                at(statement).first = test;
                expect(JsToken_RightParen, "expected )");
                eat(JsToken_Semicolon);
                return statement;
            }
            if (isName("break") || isName("continue")) {
                bool isBreak = isName("break");
                next();
                uint32_t statement = node(isBreak ? JsNodeKind_Break : JsNodeKind_Continue);
                if (lex.token == JsToken_Name && !lex.newlineBefore && !isReserved()) {
                    at(statement).name = tokenName();
                    next();
                }
                semicolon();
                return statement;
            }
            if (isName("throw")) {
                next();
                if (lex.newlineBefore)
                    return failNode("a line break after throw");
                uint32_t statement = node(JsNodeKind_Throw);
                at(statement).line = line;
                uint32_t value = parseExpression();
                at(statement).first = value;
                semicolon();
                return statement;
            }
            if (isName("try"))
                return parseTry();
            if (isName("switch"))
                return parseSwitch();
            if (isName("with")) {
                if (strict)
                    return failNode("with is not allowed in strict mode");
                next();
                if (!expect(JsToken_LeftParen, "expected ("))
                    return kJsNone;
                uint32_t statement = node(JsNodeKind_With);
                uint32_t object = parseExpression();
                at(statement).first = object;
                if (!expect(JsToken_RightParen, "expected )"))
                    return kJsNone;
                uint32_t body = parseSubStatement();
                at(statement).second = body;
                return statement;
            }
            if (isName("debugger")) {
                next();
                semicolon();
                return node(JsNodeKind_Debugger);
            }
            if (isName("class")) {
                uint32_t classDeclaration = node(JsNodeKind_ClassDecl);
                uint32_t cls = parseClass(true);
                at(classDeclaration).first = cls;
                return classDeclaration;
            }
            if (isName("export"))
                return failNode("an export is only at a module's top level");
            if (isName("import") && !aheadIs(JsToken_LeftParen) && !aheadIs(JsToken_Dot))
                return failNode("an import declaration is only at a module's top level");
            // A label.
            if (!isReserved()) {
                LexerState saved = lex;
                uint32_t name = tokenName();
                next();
                if (eat(JsToken_Colon)) {
                    // A label is not one of the labels around it
                    // (ecma262/#sec-static-semantics-containsduplicatelabels).
                    for (uint32_t i = labelBase; i < labels.count; ++i) {
                        if (labels.data[i] == name)
                            return failNode("a label is inside a label of the same name");
                    }
                    uint32_t statement = node(JsNodeKind_Labeled);
                    at(statement).name = name;
                    labels.push(name);
                    uint32_t body = parseSubStatement(SubStatement_Label);
                    labels.pop();
                    at(statement).first = body;
                    return statement;
                }
                lex = saved;
            }
        }
        return parseExpressionStatement();
    }

    // An ExpressionStatement (ecma262/#prod-ExpressionStatement).
    uint32_t parseExpressionStatement() {
        uint32_t line = lex.line;
        uint32_t statement = node(JsNodeKind_Expression);
        at(statement).line = line;
        uint32_t expression = parseExpression();
        at(statement).first = expression;
        semicolon();
        return statement;
    }

    // A TryStatement (ecma262/#prod-TryStatement) after `try`.
    uint32_t parseTry() {
        next();
        uint32_t statement = node(JsNodeKind_Try);
        if (lex.token != JsToken_LeftBrace)
            return failNode("expected {");
        uint32_t block = parseBlock();
        at(statement).first = block;
        if (isName("catch")) {
            next();
            if (eat(JsToken_LeftParen)) {
                uint32_t parameter = parseBindingTarget();
                if (parameter == kJsNone)
                    return kJsNone;
                at(statement).fourth = parameter;
                if (!expect(JsToken_RightParen, "expected )"))
                    return kJsNone;
            }
            if (lex.token != JsToken_LeftBrace)
                return failNode("expected {");
            uint32_t handler = parseBlock();
            at(statement).second = handler;
        }
        if (isName("finally")) {
            next();
            if (lex.token != JsToken_LeftBrace)
                return failNode("expected {");
            uint32_t finalizer = parseBlock();
            at(statement).third = finalizer;
        }
        if (at(statement).second == kJsNone && at(statement).third == kJsNone)
            return failNode("expected catch or finally");
        return statement;
    }

    // A SwitchStatement (ecma262/#prod-SwitchStatement) after `switch`.
    uint32_t parseSwitch() {
        next();
        if (!expect(JsToken_LeftParen, "expected ("))
            return kJsNone;
        uint32_t statement = node(JsNodeKind_Switch);
        uint32_t discriminant = parseExpression();
        at(statement).first = discriminant;
        if (!expect(JsToken_RightParen, "expected )") || !expect(JsToken_LeftBrace, "expected {"))
            return kJsNone;
        RawArray<uint32_t> cases{};
        bool hasDefault = false;
        while (lex.token != JsToken_RightBrace && !failed) {
            uint32_t clause = node(JsNodeKind_Case);
            if (isName("case")) {
                next();
                uint32_t test = parseExpression();
                at(clause).first = test;
            } else if (isName("default")) {
                if (hasDefault) {
                    fail("a switch has more than one default");
                    break;
                }
                hasDefault = true;
                next();
            } else {
                fail("expected case or default");
                break;
            }
            if (!expect(JsToken_Colon, "expected :"))
                break;
            RawArray<uint32_t> statements{};
            uint32_t outerCase = caseDepth;
            caseDepth = statementDepth + 1;
            while (lex.token != JsToken_RightBrace && !isName("case") && !isName("default") && !failed)
                statements.push(parseStatement());
            caseDepth = outerCase;
            setList(clause, statements);
            statements.reset();
            cases.push(clause);
        }
        setList(statement, cases);
        cases.reset();
        expect(JsToken_RightBrace, "expected }");
        return statement;
    }

    // A Script (ecma262/#prod-Script). A script starts with a hashbang comment if it starts with #!, which runs to the
    // first line terminator (ecma262/#sec-hashbang).
    void skipHashbang() {
        if (source.size >= 2 && source.data[0] == '#' && source.data[1] == '!') {
            size_t at = 2;
            while (at < source.size && !isLineTerminatorAt(source, at))
                ++at;
            lex.at = at;
        }
    }

    uint32_t parseProgram() {
        uint32_t program = node(JsNodeKind_Program);
        RawArray<uint32_t> statements{};
        bool directives = !module;
        bool legacyEscape = false;
        bool useStrict = false;
        if (module)
            at(program).flags |= JsNodeFlag_Module | JsNodeFlag_Strict;
        while (lex.token != JsToken_End && !failed) {
            directives = directives && directive(&legacyEscape, &useStrict);
            if (useStrict)
                at(program).flags |= JsNodeFlag_Strict;
            if (module && isName("import") && !aheadIs(JsToken_LeftParen) && !aheadIs(JsToken_Dot))
                statements.push(parseImportDeclaration());
            else if (module && isName("export"))
                statements.push(parseExportDeclaration());
            else
                statements.push(parseStatement());
        }
        if (topLevelAwait)
            at(program).flags |= JsNodeFlag_Async;
        setList(program, statements);
        statements.reset();
        exportedNames.reset();
        labels.reset();
        arrows.reset();
        return program;
    }

    // Returns true if the token after this one is `token`.
    bool aheadIs(JsToken token) {
        LexerState saved = lex;
        next();
        bool is = lex.token == token;
        lex = saved;
        return is;
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Modules (ecma262/#sec-modules)

    // An ImportCall (ecma262/#prod-ImportCall) at `import`: its specifier and its options, with a comma after either.
    uint32_t parseImportCall() {
        uint32_t line = lex.line;
        next();
        next();
        uint32_t call = node(JsNodeKind_ImportCall);
        at(call).line = line;
        if (lex.token == JsToken_RightParen)
            return failNode("import() takes a specifier");
        uint32_t specifier = parseAssignment();
        at(call).first = specifier;
        if (eat(JsToken_Comma) && lex.token != JsToken_RightParen) {
            uint32_t options = parseAssignment();
            at(call).second = options;
            eat(JsToken_Comma);
        }
        if (!expect(JsToken_RightParen, "expected )"))
            return kJsNone;
        return call;
    }

    // import.meta (ecma262/#prod-ImportMeta), which only a module has.
    uint32_t parseImportMeta() {
        next();
        next();
        if (!isName("meta"))
            return failNode("expected import.meta");
        if (!module)
            return failNode("import.meta is only in a module");
        next();
        return node(JsNodeKind_ImportMeta);
    }

    // Returns true if WTF-8 text has no lone surrogate (ecma262/#sec-isstringwellformedunicode).
    static bool wellFormed(PrStringView text) {
        for (size_t i = 0; i + 1 < text.size; ++i) {
            if (uint8_t(text.data[i]) == 0xED && uint8_t(text.data[i + 1]) >= 0xA0)
                return false;
        }
        return true;
    }

    // A ModuleExportName (ecma262/#prod-ModuleExportName): an IdentifierName, or a string literal of well-formed
    // Unicode. Writes whether it was a string.
    bool parseExportName(uint32_t* out, bool* isString) {
        *isString = lex.token == JsToken_String;
        if (*isString) {
            PrStringView text = stringText(lex.string);
            if (!wellFormed(text))
                return fail("a module's export name is not well-formed Unicode");
            *out = jsNameFromText(heap, text);
            next();
            return true;
        }
        if (lex.token != JsToken_Name)
            return fail("expected a name");
        *out = tokenName();
        next();
        return true;
    }

    // A binding that an import declares: an identifier that strict code may bind.
    bool parseImportBinding(uint32_t* out) {
        if (lex.token != JsToken_Name || isReserved())
            return fail("expected a name to bind");
        *out = tokenName();
        if (isStrictReservedName(*out))
            return fail("an import cannot bind eval or arguments");
        next();
        return true;
    }

    // A FromClause's specifier, and the WithClause (ecma262/#prod-WithClause) after it, as one of the module's
    // requests. The only attribute is type.
    bool parseRequest(uint32_t* out) {
        if (lex.token != JsToken_String)
            return fail("expected a module specifier");
        uint32_t specifier = lex.string;
        next();
        uint32_t type = kJsNone;
        if (isName("with") && !lex.newlineBefore) {
            next();
            if (!expect(JsToken_LeftBrace, "expected {"))
                return false;
            RawArray<uint32_t> keys{};
            while (lex.token != JsToken_RightBrace && !failed) {
                uint32_t key = kJsNone;
                bool isString = false;
                if (!parseExportName(&key, &isString))
                    break;
                for (uint32_t i = 0; i < keys.count; ++i) {
                    if (keys.data[i] == key)
                        fail("an import attribute is given twice");
                }
                keys.push(key);
                if (!expect(JsToken_Colon, "expected :"))
                    break;
                if (lex.token != JsToken_String) {
                    fail("an import attribute's value is a string");
                    break;
                }
                if (jsStringView(jsNameString(heap, key)) == "type")
                    type = lex.string;
                else
                    fail("an import attribute is not supported");
                next();
                if (!eat(JsToken_Comma))
                    break;
            }
            keys.reset();
            if (failed || !expect(JsToken_RightBrace, "expected }"))
                return false;
        }
        for (uint32_t i = 0; i < tree->requests.count; ++i) {
            const JsModuleRequest& request = tree->requests.data[i];
            bool sameType = (request.type == kJsNone) == (type == kJsNone) &&
                (type == kJsNone || stringText(request.type) == stringText(type));
            if (sameType && stringText(request.specifier) == stringText(specifier)) {
                *out = i;
                return true;
            }
        }
        if (tree->requests.count == 0xFFFF)
            return fail("a module imports too many modules");
        tree->requests.push({specifier, type});
        *out = tree->requests.count - 1;
        return true;
    }

    // An ImportSpecifier's node, of a namespace if `imported` is kJsNone.
    uint32_t importSpecifier(uint32_t local, uint32_t imported) {
        uint32_t specifier = node(JsNodeKind_ImportSpecifier);
        at(specifier).name = local;
        at(specifier).string = imported;
        if (imported == kJsNone)
            at(specifier).flags |= JsNodeFlag_Star;
        at(specifier).line = lex.line;
        return specifier;
    }

    // An ExportSpecifier's node, of a namespace if `local` is kJsNone.
    uint32_t exportSpecifier(uint32_t local, uint32_t exported, uint32_t line) {
        uint32_t specifier = node(JsNodeKind_ExportSpecifier);
        at(specifier).name = local;
        at(specifier).string = exported;
        if (local == kJsNone)
            at(specifier).flags |= JsNodeFlag_Star;
        at(specifier).line = line;
        return specifier;
    }

    // An ImportDeclaration (ecma262/#prod-ImportDeclaration) at `import`.
    uint32_t parseImportDeclaration() {
        uint32_t line = lex.line;
        next();
        uint32_t declaration = node(JsNodeKind_Import);
        at(declaration).line = line;
        RawArray<uint32_t> specifiers{};
        bool ok = true;
        if (lex.token != JsToken_String) {
            bool more = true;
            if (lex.token == JsToken_Name) {
                uint32_t local = kJsNone;
                ok = parseImportBinding(&local);
                if (ok)
                    specifiers.push(importSpecifier(local, jsNameFromText(heap, "default")));
                more = ok && eat(JsToken_Comma);
            }
            if (ok && more && eat(JsToken_Star)) {
                uint32_t local = kJsNone;
                ok = isName("as") || fail("expected as");
                if (ok)
                    next();
                ok = ok && parseImportBinding(&local);
                if (ok)
                    specifiers.push(importSpecifier(local, kJsNone));
            } else if (ok && more && eat(JsToken_LeftBrace)) {
                while (ok && lex.token != JsToken_RightBrace) {
                    uint32_t imported = kJsNone;
                    bool isString = false;
                    bool reserved = lex.token == JsToken_Name && isReserved();
                    ok = parseExportName(&imported, &isString);
                    uint32_t local = imported;
                    if (ok && isName("as")) {
                        next();
                        ok = parseImportBinding(&local);
                    } else if (ok && (isString || reserved || isStrictReservedName(imported))) {
                        ok = fail("an import of this name needs as");
                    }
                    if (ok)
                        specifiers.push(importSpecifier(local, imported));
                    if (!eat(JsToken_Comma))
                        break;
                }
                ok = ok && expect(JsToken_RightBrace, "expected }");
            } else if (ok && more) {
                ok = fail("expected an import clause");
            }
            ok = ok && (isName("from") || fail("expected from"));
            if (ok)
                next();
        }
        uint32_t request = kJsNone;
        ok = ok && parseRequest(&request) && semicolon();
        setList(declaration, specifiers);
        specifiers.reset();
        at(declaration).op = uint16_t(request);
        return ok ? declaration : kJsNone;
    }

    // Records a name that the module exports, which it exports once.
    bool exportName(uint32_t name) {
        uint32_t* seen = exportedNames.findOrInsert(uintptr_t(name) + 1, 0);
        if (*seen != 0)
            return fail("a module exports a name twice");
        *seen = 1;
        return true;
    }

    // An ExportDeclaration (ecma262/#prod-ExportDeclaration) at `export`.
    uint32_t parseExportDeclaration() {
        uint32_t line = lex.line;
        next();
        uint32_t declaration = node(JsNodeKind_Export);
        at(declaration).line = line;
        RawArray<uint32_t> specifiers{};
        bool ok = true;
        if (eat(JsToken_Star)) {
            if (isName("as")) {
                next();
                uint32_t exported = kJsNone;
                bool isString = false;
                ok = parseExportName(&exported, &isString) && exportName(exported);
                specifiers.push(exportSpecifier(kJsNone, exported, line));
            } else {
                at(declaration).flags |= JsNodeFlag_Star;
            }
            ok = ok && (isName("from") || fail("expected from"));
            if (ok)
                next();
            uint32_t request = kJsNone;
            ok = ok && parseRequest(&request) && semicolon();
            at(declaration).op = uint16_t(request);
            at(declaration).flags |= JsNodeFlag_From;
        } else if (eat(JsToken_LeftBrace)) {
            // A local name must be an identifier that a binding can have, unless the names come from another module.
            bool localsValid = true;
            while (ok && lex.token != JsToken_RightBrace) {
                uint32_t local = kJsNone;
                bool isString = false;
                bool reserved = lex.token == JsToken_Name && isReserved();
                ok = parseExportName(&local, &isString);
                localsValid = localsValid && !isString && !reserved;
                uint32_t exported = local;
                if (ok && isName("as")) {
                    next();
                    ok = parseExportName(&exported, &isString);
                }
                ok = ok && exportName(exported);
                specifiers.push(exportSpecifier(local, exported, line));
                if (!eat(JsToken_Comma))
                    break;
            }
            ok = ok && expect(JsToken_RightBrace, "expected }");
            if (ok && isName("from")) {
                next();
                uint32_t request = kJsNone;
                ok = parseRequest(&request);
                at(declaration).op = uint16_t(request);
                at(declaration).flags |= JsNodeFlag_From;
            } else if (ok && !localsValid) {
                ok = fail("an export of a module's own names names its bindings");
            }
            ok = ok && semicolon();
        } else if (isName("default")) {
            next();
            at(declaration).flags |= JsNodeFlag_Default;
            ok = exportName(jsNameFromText(heap, "default"));
            bool asyncArrow = false;
            uint32_t exported = kJsNone;
            if (ok && isName("function")) {
                size_t start = lex.tokenStart;
                next();
                exported = node(JsNodeKind_FunctionDecl);
                uint32_t function = parseFunction(false, false, start);
                at(exported).first = function;
            } else if (ok && asyncAhead(&asyncArrow) && !asyncArrow) {
                size_t start = lex.tokenStart;
                next();
                next();
                exported = node(JsNodeKind_FunctionDecl);
                uint32_t function = parseFunction(false, true, start);
                at(exported).first = function;
            } else if (ok && isName("class")) {
                exported = node(JsNodeKind_ClassDecl);
                uint32_t cls = parseClass(false);
                at(exported).first = cls;
            } else if (ok) {
                exported = parseAssignment();
                ok = semicolon();
            }
            at(declaration).first = exported;
        } else {
            JsDeclaration kind = JsDeclaration_Var;
            bool asyncArrow = false;
            uint32_t exported = kJsNone;
            if (isName("var")) {
                next();
                exported = parseVar(JsDeclaration_Var, true);
                ok = semicolon();
            } else if (lexicalAhead(&kind) && !isUsing(kind)) {
                next();
                exported = parseVar(kind, true);
                ok = semicolon();
            } else if (isName("function") || isName("class") || (asyncAhead(&asyncArrow) && !asyncArrow)) {
                exported = parseStatement();
            } else {
                ok = fail("expected a declaration to export");
            }
            if (ok && exported != kJsNone) {
                RawArray<uint32_t> names{};
                const JsNode& exportedNode = at(exported);
                if (exportedNode.kind == JsNodeKind_Var) {
                    for (uint32_t i = 0; i < exportedNode.listCount; ++i)
                        jsBoundNames(tree, at(tree->lists.data[exportedNode.listStart + i]).first, &names);
                } else if (exportedNode.kind == JsNodeKind_FunctionDecl || exportedNode.kind == JsNodeKind_ClassDecl) {
                    names.push(at(exportedNode.first).name);
                }
                for (uint32_t i = 0; i < names.count && ok; ++i)
                    ok = exportName(names.data[i]);
                names.reset();
            }
            at(declaration).first = exported;
        }
        setList(declaration, specifiers);
        specifiers.reset();
        return ok ? declaration : kJsNone;
    }
};

} // namespace

void jsTreeReset(JsTree* tree) {
    tree->nodes.reset();
    tree->lists.reset();
    tree->text.reset();
    tree->stringStarts.reset();
    tree->requests.reset();
    for (PrRegex* regex : tree->regexes)
        prRegexRelease(regex);
    tree->regexes.reset();
}

PrStringView jsTreeString(const JsTree* tree, uint32_t string) {
    uint32_t start = tree->stringStarts.data[string];
    uint32_t end = string + 1 < tree->stringStarts.count ? tree->stringStarts.data[string + 1] : tree->text.count;
    return {tree->text.data + start, end - start};
}

bool jsIsPattern(const JsTree* tree, uint32_t index) {
    JsNodeKind kind = tree->nodes.data[index].kind;
    return kind == JsNodeKind_ArrayPattern || kind == JsNodeKind_ObjectPattern;
}

void jsBoundNames(const JsTree* tree, uint32_t target, RawArray<uint32_t>* names) {
    if (target == kJsNone)
        return;
    const JsNode& node = tree->nodes.data[target];
    switch (node.kind) {
        case JsNodeKind_Identifier:
            names->push(node.name);
            break;
        case JsNodeKind_Default:
        case JsNodeKind_Rest:
            jsBoundNames(tree, node.first, names);
            break;
        case JsNodeKind_ArrayPattern:
        case JsNodeKind_ObjectPattern:
            for (uint32_t i = 0; i < node.listCount; ++i) {
                uint32_t element = tree->lists.data[node.listStart + i];
                if (element != kJsNone && tree->nodes.data[element].kind == JsNodeKind_Property)
                    element = tree->nodes.data[element].second;
                jsBoundNames(tree, element, names);
            }
            break;
        default:
            break;
    }
}

void jsSourceErrorReset(JsSourceError* error) {
    prRawStringReset(&error->message);
}

bool jsIsIdentifierName(PrStringView text) {
    if (text.size == 0)
        return false;
    for (size_t at = 0; at < text.size;) {
        uint32_t c = 0;
        size_t first = at;
        at += prWtf8Decode(text, at, &c);
        if (first == 0 ? !isIdentifierStart(c) : !isIdentifierPart(c))
            return false;
    }
    return true;
}

bool jsParse(JsHeap* heap, PrStringView source, uint32_t firstLine, const JsParseFunction* PR_NULLABLE function,
        JsTree* tree, JsSourceError* error) {
    Parser parser = {.heap = heap, .source = source, .tree = tree, .error = error, .staticBlockDepth = kJsNone};
    jsStackMark(parser.heap);
    // The Function constructor's body is a function's.
    parser.context.newTarget = function != nullptr;
    parser.context.generator = function != nullptr && function->generator;
    parser.context.async = function != nullptr && function->async;
    parser.lex.line = function != nullptr ? 1 : firstLine;
    tree->source = source;
    if (function == nullptr) {
        parser.skipHashbang();
        parser.next();
        tree->root = parser.parseProgram();
        return !parser.failed;
    }

    // A Function constructor's body, whose parameters are their own text: the program holds one function, whose source
    // text is the one that the constructor makes.
    tree->source = function->text;
    uint32_t program = parser.node(JsNodeKind_Program);
    uint32_t node = parser.node(JsNodeKind_Function);
    parser.at(node).sourceStart = 0;
    parser.at(node).sourceEnd = uint32_t(function->text.size);
    parser.source = function->parameters;
    parser.spanOffset = function->parametersAt;
    parser.parameterText = true;
    parser.next();
    RawArray<uint32_t> params{};
    JsNodeFlags flags = 0;
    bool ok = true;
    // The parameters are their own text, whose end ends them.
    ok = parser.parseParameterList(&params, &flags, JsToken_End);
    if (ok && parser.lex.token != JsToken_End)
        ok = parser.fail("malformed parameters");
    parser.setList(node, params);
    params.reset();
    parser.at(node).flags |= flags;
    if (function->generator)
        parser.at(node).flags |= JsNodeFlag_Generator;
    if (function->async)
        parser.at(node).flags |= JsNodeFlag_Async;
    if (!ok)
        return false;
    // The scans' records are by offsets into the parameters' text, which the body's offsets would meet again.
    parser.arrows.clear();
    parser.source = source;
    parser.spanOffset = function->bodyAt;
    parser.parameterText = false;
    parser.lex = {};
    parser.lex.line = 1;
    parser.next();
    RawArray<uint32_t> statements{};
    bool directives = true;
    bool legacyEscape = false;
    bool useStrict = false;
    ++parser.functionDepth;
    while (parser.lex.token != JsToken_End && !parser.failed) {
        directives = directives && parser.directive(&legacyEscape, &useStrict);
        statements.push(parser.parseStatement());
    }
    if (useStrict)
        parser.at(node).flags |= JsNodeFlag_Strict;
    parser.checkFunction(node, useStrict);
    uint32_t body = parser.node(JsNodeKind_Block);
    parser.setList(body, statements);
    statements.reset();
    parser.at(node).first = body;
    uint32_t wrapper = parser.node(JsNodeKind_Expression);
    parser.at(wrapper).first = node;
    RawArray<uint32_t> top{};
    top.push(wrapper);
    parser.setList(program, top);
    top.reset();
    parser.labels.reset();
    parser.arrows.reset();
    tree->root = program;
    return !parser.failed;
}

bool jsParseEval(JsHeap* heap, PrStringView source, const JsParseEval* context, JsTree* tree, JsSourceError* error) {
    Parser parser = {.heap = heap, .source = source, .tree = tree, .error = error, .staticBlockDepth = kJsNone};
    jsStackMark(parser.heap);
    parser.strict = context->strict;
    parser.context.newTarget = context->newTarget;
    parser.context.superProperty = context->superProperty;
    parser.context.superCall = context->superCall;
    parser.context.fieldInitializer = context->fieldInitializer;
    // The classes around the call declare the private names that the code may reference, as a class around it would.
    bool classes = context->privateNameCount != 0;
    if (classes) {
        parser.privateScopes.push({});
        for (uint32_t i = 0; i < context->privateNameCount; ++i) {
            Parser::PrivateScope& scope = parser.privateScopes.last();
            scope.names.findOrInsert(uintptr_t(context->privateNames[i]) + 1, scope.declared.count);
            scope.declared.push({context->privateNames[i], JsPropertyKind_Field, false, false});
        }
    }
    tree->source = source;
    parser.lex.line = 1;
    parser.skipHashbang();
    parser.next();
    tree->root = parser.parseProgram();
    if (classes)
        parser.endPrivateScope();
    if (context->strict && !parser.failed)
        parser.at(tree->root).flags |= JsNodeFlag_Strict;
    return !parser.failed;
}

bool jsParseModule(JsHeap* heap, PrStringView source, uint32_t firstLine, JsTree* tree, JsSourceError* error) {
    Parser parser = {
        .heap = heap,
        .source = source,
        .tree = tree,
        .error = error,
        .module = true,
        .staticBlockDepth = kJsNone,
    };
    jsStackMark(parser.heap);
    // A module's code is strict, and its top level awaits as an async function's body does.
    parser.strict = true;
    parser.context.async = true;
    parser.lex.line = firstLine;
    tree->source = source;
    parser.skipHashbang();
    parser.next();
    tree->root = parser.parseProgram();
    return !parser.failed;
}

} // namespace pr_impl
