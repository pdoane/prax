// The parser: a script's source, read into a tree of nodes that the compiler walks.
//
// ecma262 - https://tc39.es/ecma262/

#pragma once

#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The kinds of nodes. Each kind's fields are listed in JsNode.
enum {
    // Statements
    JsNodeKind_Program,         // list: statements
    JsNodeKind_Var,             // op: JsDeclaration; list: Declarator
    JsNodeKind_Declarator,      // first: target, an Identifier or a pattern; second: initializer or none
    JsNodeKind_FunctionDecl,    // first: Function
    JsNodeKind_ClassDecl,       // first: Class
    JsNodeKind_Return,          // first: value or none
    JsNodeKind_If,              // first: test; second: consequent; third: alternate or none
    JsNodeKind_For,             // first: init or none; second: test or none; third: update or none; fourth: body
    JsNodeKind_ForIn,           // first: Var or a target; second: object; fourth: body
    JsNodeKind_ForOf,           // as ForIn
    JsNodeKind_While,           // first: test; fourth: body
    JsNodeKind_DoWhile,         // first: test; fourth: body
    JsNodeKind_Break,           // name: label or kJsNone
    JsNodeKind_Continue,        // name: label or kJsNone
    JsNodeKind_Throw,           // first: value
    JsNodeKind_Try,             // first: block; fourth: catch parameter, an Identifier or a pattern, or none; second:
                                // catch block or none; third: finally block or none
    JsNodeKind_Block,           // list: statements
    JsNodeKind_Expression,      // first: expression
    JsNodeKind_Empty,
    JsNodeKind_Labeled,         // name: label; first: statement
    JsNodeKind_Switch,          // first: discriminant; list: Case
    JsNodeKind_Case,            // first: test or none for default; list: statements
    JsNodeKind_With,            // first: object; second: body
    JsNodeKind_Debugger,
    JsNodeKind_Import,          // an ImportDeclaration: op: its request; list: ImportSpecifier
    JsNodeKind_ImportSpecifier, // name: the local binding; string: the heap name that it imports; flags: star for the
                                // module's namespace
    JsNodeKind_Export,          // an ExportDeclaration: first: a declaration that it exports, or the expression of a
                                // default export; list: ExportSpecifier; op: its request, with flags from; flags:
                                // default, or star for `export * from`
    JsNodeKind_ExportSpecifier, // name: the local name, or the name that the request exports; string: the heap name
                                // that the module exports it as; flags: star for the request's namespace

    // Expressions
    JsNodeKind_Number,          // number
    JsNodeKind_BigInt,          // string: the literal's digits, without their prefix or separators; op: their radix
    JsNodeKind_String,          // string: index in the tree's strings
    JsNodeKind_Template,        // list: alternating String parts and expressions, beginning with a part
    JsNodeKind_TemplateObject,  // a tagged template's strings (ecma262/#sec-gettemplateobject). list: for each part, a
                                // String of its cooked string, whose string is kJsNone where an escape is malformed,
                                // and then a String of its raw string
    JsNodeKind_RegExp,          // string: the pattern; op: its JsRegExpFlags
    JsNodeKind_Identifier,      // name
    JsNodeKind_This,
    JsNodeKind_Null,
    JsNodeKind_True,
    JsNodeKind_False,
    JsNodeKind_Array,           // list: elements, each an expression or a Spread, with none for a hole
    JsNodeKind_Object,          // list: Property or Spread
    JsNodeKind_Property,        // op: JsPropertyKind; first: key (Identifier name or computed expression); second:
                                // value; flags: computed
    JsNodeKind_Function,        // name or kJsNone; list: parameters, each a target or a Default; first: the body, a
                                // Block or a concise arrow's expression; flags: arrow, concise, rest
    JsNodeKind_Default,         // first: target; second: the value that it takes for undefined
    JsNodeKind_Unary,           // op: token; first: operand
    JsNodeKind_Update,          // op: token (++ or --); flags: prefix; first: target
    JsNodeKind_Binary,          // op: token; first, second
    JsNodeKind_Logical,         // op: token (&&, || or ??); first, second
    JsNodeKind_Conditional,     // first: test; second: consequent; third: alternate
    JsNodeKind_Assign,          // op: token (= or a compound operator); first: target; second: value
    JsNodeKind_Call,            // first: callee; list: arguments, each an expression or a Spread
    JsNodeKind_New,             // first: callee; list: arguments, as Call
    JsNodeKind_Member,          // first: object; name, which is "#name" for a private name; flags: private
    JsNodeKind_Index,           // first: object; second: key
    JsNodeKind_Sequence,        // list: expressions
    JsNodeKind_Class,           // name or kJsNone; first: heritage or none; second: constructor Function or none; list:
                                // Property elements
    JsNodeKind_Super,           // a Member's or an Index's object, of a property of the home object's prototype
    JsNodeKind_SuperCall,       // list: arguments, as Call
    JsNodeKind_NewTarget,
    JsNodeKind_PrivateName,     // name, "#name": the left of `in`, which asks whether an object has the private element
    JsNodeKind_Yield,           // first: value or none; flags: delegate
    JsNodeKind_Await,           // first: value
    JsNodeKind_OptionalChain,   // first: the chain, whose optional links (JsNodeFlag_Optional) end it with undefined
    JsNodeKind_Spread,          // first: an iterable whose values are elements or arguments, or an object whose
                                // properties an object literal copies
    JsNodeKind_ImportMeta,      // import.meta
    JsNodeKind_ImportCall,      // import(): first: the specifier; second: the options or none

    // Patterns, which destructure a value into targets. A declaration's or a parameter's targets are Identifiers that
    // it binds, and an assignment's are any that it can assign to.
    JsNodeKind_ArrayPattern,    // list: elements, each a target, a Default or a Rest last, with none for a hole
    JsNodeKind_ObjectPattern,   // list: Property, whose second is a target or a Default, and a Rest last
    JsNodeKind_Rest,            // first: target, which takes what the pattern's other elements leave
};
typedef uint8_t JsNodeKind;

// How a declaration binds its names. A using declaration's and an await using declaration's
// (tc39/proposal-explicit-resource-management/#sec-let-const-using-and-await-using-declarations) bind as a const's, and
// add their values to their scope's resources, which it disposes of as it ends.
enum {
    JsDeclaration_Var,
    JsDeclaration_Let,
    JsDeclaration_Const,
    JsDeclaration_Using,
    JsDeclaration_AwaitUsing,
};
typedef uint8_t JsDeclaration;

// What an object literal's property defines.
enum {
    JsPropertyKind_Value,
    JsPropertyKind_Getter,
    JsPropertyKind_Setter,
    JsPropertyKind_Field,       // a class's field; second: its initializer Function or none
    JsPropertyKind_StaticBlock, // a class's static block; second: its Function
    JsPropertyKind_Proto,       // an object literal's __proto__: value, which sets its prototype
                                // (ecma262/#sec-runtime-semantics-propertydefinitionevaluation)
};
typedef uint8_t JsPropertyKind;

// Flags of nodes.
enum {
    JsNodeFlag_Prefix = 1 << 0,            // an Update before its operand
    JsNodeFlag_Computed = 1 << 1,          // a Property whose key is an expression
    JsNodeFlag_Arrow = 1 << 2,             // a Function
    JsNodeFlag_Concise = 1 << 3,           // an arrow whose body is an expression
    JsNodeFlag_Rest = 1 << 4,              // a Function whose last parameter gathers the rest
    JsNodeFlag_Strict = 1 << 5,            // a Function or Program whose code is strict
    JsNodeFlag_Shorthand = 1 << 6,         // a Property written as its name alone
    JsNodeFlag_Parenthesized = 1 << 7,     // an expression written between parentheses
    JsNodeFlag_Static = 1 << 8,            // a class's Property of the constructor, not of the prototype
    JsNodeFlag_Method = 1 << 9,            // a Function of a method, accessor, field initializer or static block, which
                                           // has a home object and no prototype
    JsNodeFlag_ClassConstructor = 1 << 10, // a Function that only new may call
    JsNodeFlag_Derived = 1 << 11,          // a class constructor whose class extends another
    JsNodeFlag_FollowedByComma = 1 << 12,  // an element of an array literal, which a pattern's rest cannot be
    JsNodeFlag_Generator = 1 << 13,        // a Function whose calls make generators
    JsNodeFlag_Delegate = 1 << 14,         // a Yield of each value of an iterable, yield*
    JsNodeFlag_Private = 1 << 15,          // a Member or a class's Property whose name is a private name
    JsNodeFlag_Async = 1 << 16,            // a Function whose calls return promises, and whose body may await, or a
                                           // ForOf of `for await`
    JsNodeFlag_Optional = 1 << 17,         // a Member, Index or Call after ?., whose object or callee may be nullish
    JsNodeFlag_Module = 1 << 18,           // a Program of a module, whose top level may await (JsNodeFlag_Async)
    JsNodeFlag_Default = 1 << 19,          // an Export of the module's default
    JsNodeFlag_Star = 1 << 20,             // an Export of every name that its request exports, as export * does, or an
                                           // ImportSpecifier or ExportSpecifier of a namespace
    JsNodeFlag_From = 1 << 21,             // an Export of names of its request
    JsNodeFlag_DirectEval = 1 << 22,       // a Call whose callee is the name eval, which calls %eval% as a direct eval
                                           // (ecma262/#sec-function-calls-runtime-semantics-evaluation)
};
typedef uint32_t JsNodeFlags;

// A node of the tree. Fields that a kind does not use are kJsNone or zero.
struct JsNode {
    JsNodeKind kind;
    JsNodeFlags flags;
    uint16_t op;
    uint32_t line;
    uint32_t name;              // a name of the heap
    uint32_t first;
    uint32_t second;
    uint32_t third;
    uint32_t fourth;
    uint32_t listStart;         // in the tree's lists
    uint32_t listCount;
    double number;
    uint32_t string;
    uint32_t sourceStart;       // where a Function's or a Class's source text starts in the tree's source
    uint32_t sourceEnd;         // and where it ends, which Function.prototype.toString gives
};

// A module that a module imports (ecma262/#sec-modulerequest-record): its specifier and the type that its import
// attributes give, each a string of the tree, or kJsNone for a module of JavaScript.
struct JsModuleRequest {
    uint32_t specifier;
    uint32_t type;
};

// A parsed script: its nodes, the lists that nodes name, and the text of its literals, in a string's form (JsString). A
// module's tree has its requests, each once, in the order of the source.
struct JsTree {
    RawArray<JsNode> nodes;
    RawArray<uint32_t> lists;
    RawArray<char> text;
    RawArray<uint32_t> stringStarts;    // by string: its start in text, and the next string's start ends it
    RawArray<JsModuleRequest> requests;

    // The regexes of the tree's literals, compiled as the parser checks them, each held by the tree, which a literal's
    // node names by its number.
    RawArray<PrRegex*> regexes;
    uint32_t root;
    PrStringView source;                // the text that its nodes' source text is of, which the tree does not own
};

// Frees a tree's storage.
void jsTreeReset(JsTree* tree);

// The text of one of a tree's strings.
PrStringView jsTreeString(const JsTree* tree, uint32_t string);

// The tokens of the language. Punctuators are their own enumerators, and a keyword is a name.
enum {
    JsToken_End,
    JsToken_Name,
    JsToken_PrivateName,        // `#name`: name is the interned "#name"
    JsToken_Number,
    JsToken_BigInt,             // string: the digits, without their prefix or separators; op: their radix
    JsToken_String,
    JsToken_Template,           // a template's part: string is the cooked text; op is 1 if the part ends the template
    JsToken_LeftBrace,
    JsToken_RightBrace,
    JsToken_LeftParen,
    JsToken_RightParen,
    JsToken_LeftBracket,
    JsToken_RightBracket,
    JsToken_Dot,
    JsToken_Ellipsis,
    JsToken_Semicolon,
    JsToken_Comma,
    JsToken_Less,
    JsToken_Greater,
    JsToken_LessEqual,
    JsToken_GreaterEqual,
    JsToken_Equal,              // ==
    JsToken_NotEqual,
    JsToken_StrictEqual,
    JsToken_StrictNotEqual,
    JsToken_Plus,
    JsToken_Minus,
    JsToken_Star,
    JsToken_Slash,
    JsToken_Percent,
    JsToken_StarStar,
    JsToken_PlusPlus,
    JsToken_MinusMinus,
    JsToken_ShiftLeft,
    JsToken_ShiftRight,
    JsToken_ShiftRightUnsigned,
    JsToken_Ampersand,
    JsToken_Bar,
    JsToken_Caret,
    JsToken_Bang,
    JsToken_Tilde,
    JsToken_AmpersandAmpersand,
    JsToken_BarBar,
    JsToken_QuestionQuestion,
    JsToken_Question,
    JsToken_QuestionDot,
    JsToken_Colon,
    JsToken_Assign,
    JsToken_PlusAssign,
    JsToken_MinusAssign,
    JsToken_StarAssign,
    JsToken_SlashAssign,
    JsToken_PercentAssign,
    JsToken_StarStarAssign,
    JsToken_ShiftLeftAssign,
    JsToken_ShiftRightAssign,
    JsToken_ShiftRightUnsignedAssign,
    JsToken_AmpersandAssign,
    JsToken_BarAssign,
    JsToken_CaretAssign,
    JsToken_AmpersandAmpersandAssign,
    JsToken_BarBarAssign,
    JsToken_QuestionQuestionAssign,
    JsToken_Arrow,
    // Unary operators that are names in the source.
    JsToken_Typeof,
    JsToken_Void,
    JsToken_Delete,
    JsToken_In,
    JsToken_Instanceof,
};
typedef uint8_t JsToken;

// Returns true if a node is a pattern: an ArrayPattern or an ObjectPattern.
bool jsIsPattern(const JsTree* tree, uint32_t index);

// Appends the names that a target binds: an Identifier's, or a pattern's, in the order they appear. A Default's are its
// target's.
void jsBoundNames(const JsTree* tree, uint32_t target, RawArray<uint32_t>* names);

// A function that the Function constructor and its kin make from text: its parameters, and whether it is a generator.
struct JsParseFunction {
    PrStringView parameters;
    bool generator;
    bool async;

    // The function's source text (ecma262/#sec-createdynamicfunction), whose parameters and body are the parameters and
    // the source at these offsets.
    PrStringView text;
    uint32_t parametersAt;
    uint32_t bodyAt;
};

// Why source text does not compile: the message and its line, and the error that it throws, a SyntaxError, or a
// RangeError for code that nests past what the native stack holds (jsStackPassed), as a call that recurses that deep
// throws one. jsSourceErrorReset frees the message.
struct JsSourceError {
    PrRawString message;
    uint32_t line;
    PrJsErrorKind kind;
};
void jsSourceErrorReset(JsSourceError* error);

// Returns true if `text`, WTF-8, is an IdentifierName (ecma262/#prod-IdentifierName) written without escapes.
bool jsIsIdentifierName(PrStringView text);

// Parses `source`, WTF-8, into `tree`, whose first line is `firstLine`. Names are interned in `heap`. Returns false
// with `error` if the source is not a script that the parser reads. `function`, if not null, makes the source the body
// of that function, which the program's one statement makes, and whose lines count from one.
bool jsParse(JsHeap* heap, PrStringView source, uint32_t firstLine, const JsParseFunction* PR_NULLABLE function,
    JsTree* tree, JsSourceError* error);

// What the code of a direct eval may reach of its caller's code (ecma262/#sec-performeval): strict code, new.target in
// a function, super's properties in a method and super() in a derived constructor.
struct JsParseEval {
    bool strict;
    bool newTarget;
    bool superProperty;
    bool superCall;
    bool fieldInitializer;      // the code is in a field's initializer, where it cannot name arguments

    // The private names of the classes around the call, which the code may reference (ecma262/#sec-performeval).
    const uint32_t* PR_NULLABLE privateNames;
    uint32_t privateNameCount;
};

// Parses `source` as the code of a direct eval whose caller lets it reach `context`, as jsParse parses a script.
bool jsParseEval(JsHeap* heap, PrStringView source, const JsParseEval* context, JsTree* tree, JsSourceError* error);

// Parses `source` as a module (ecma262/#sec-modules), whose code is strict and whose top level may await and import, as
// jsParse parses a script.
bool jsParseModule(JsHeap* heap, PrStringView source, uint32_t firstLine, JsTree* tree, JsSourceError* error);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
