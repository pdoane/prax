// The compiler. A first pass builds the scopes and their declarations, a second resolves every reference and marks the
// bindings that inner functions capture, and code generation then gives each binding a register, or a slot of its
// scope's environment if it is captured.

#include "js/src/js_compiler.h"

#include "pr/alloc.h"
#include "pr/assert.h"

#include "js/src/js_bigint.h"
#include "js/src/js_dispose.h"
#include "js/src/js_interp.h"
#include "js/src/js_parser.h"

namespace pr_impl {

namespace {

enum {
    ScopeKind_Script,
    ScopeKind_Module,           // a module's top level, whose bindings, but its imports, live in its environment
    ScopeKind_Function,
    ScopeKind_Block,
    ScopeKind_With,
    ScopeKind_Eval,             // an eval's code: its lexical declarations, and in strict code its vars and functions
    ScopeKind_Body,             // the body of a function whose parameters have expressions: its vars, functions and
                                // lexical declarations, which the closures of those expressions do not see
                                // (ecma262/#sec-functiondeclarationinstantiation)
};
typedef uint8_t ScopeKind;

enum {
    BindingKind_Var,
    BindingKind_Let,
    BindingKind_Const,
    BindingKind_Function,       // a function declaration's name
    BindingKind_Parameter,
    BindingKind_Catch,
    BindingKind_This,
    BindingKind_Arguments,
    BindingKind_Callee,         // a named function expression's own name
    BindingKind_With,           // a with statement's object
    BindingKind_NewTarget,      // a function's new.target
    BindingKind_FunctionObject, // a function's own object, which super reads its home object from
    BindingKind_Import,         // a module's import of another module's binding, which no write changes
    BindingKind_EvalVars,       // a sloppy function's object of the vars and functions that its direct evals declare
};
typedef uint8_t BindingKind;

struct Binding {
    uint32_t name;
    BindingKind kind;
    uint32_t scope;
    bool captured;              // an inner function reaches it, so it lives in its scope's environment
    bool used;
    uint32_t location;          // its register, or its slot in the environment if captured
    uint32_t parameter;         // a parameter's position, or kJsNone for a name that a parameter's pattern binds
    uint32_t formal;            // the position of the parameter that binds the name, a pattern's too, or kJsNone
    uint32_t entry;             // an import's entry (JsModuleImportEntry)

    // The last node of the declaration that initializes a lexical binding, or kJsNone. The parser makes nodes in the
    // order of the source, so a read whose node comes after it, in the same function and the same block, runs after the
    // declaration did, unless a switch jumps into the block past it.
    uint32_t initializedBy;

    // A reference to a lexical binding comes before the end of its declaration, so it may meet the temporal dead zone,
    // which the binding's hole at the start of its scope makes it throw for.
    bool referencedEarly;

    // A block's function of sloppy code that is no generator or async function, which another such may declare again in
    // its block (ecma262/#sec-block-level-function-declarations-web-legacy-compatibility-semantics).
    bool sloppyFunction;
};

// A sloppy block's function that is no generator or async function, which also gives a var of its name its value where
// the declaration is evaluated, unless a var of the name would collide with a lexical declaration or a parameter
// (ecma262/#sec-block-level-function-declarations-web-legacy-compatibility-semantics).
struct BlockFunction {
    uint32_t declaration;       // the FunctionDecl
    uint32_t block;             // the scope of its block
    uint32_t name;
    bool decided;               // its var scope has weighed it
    bool hoisted;               // it gives its var its value
    uint32_t var;               // the var's binding, or kJsNone for the global object's property or an eval's var
    uint32_t next;              // the next block function of its var scope, or kJsNone
};

struct Scope {
    ScopeKind kind;
    bool arrow;                 // a function scope of an arrow
    bool method;                // a function scope of a method, whose code reaches super's properties
    bool derived;               // a function scope of a derived constructor, whose this is unbound until super()
    bool field;                 // a function scope of a field's initializer, whose code has no arguments
    bool strict;                // whether the code of a function's, a script's or an eval's scope is strict
    bool forwardsVars;          // a sloppy eval's scope, whose vars and functions are its caller's var scope's
    bool recorded;              // a scope around a direct eval, which its caller's code recorded (JsEvalScope)
    bool hasEnvironment;
    bool perIteration;          // a loop's scope, whose environment each iteration copies
    bool disposes;              // a scope with using declarations, whose resources it disposes of as it ends
    bool disposesAsync;         // a scope with await using declarations, whose disposal awaits
    uint32_t disposer;          // a disposing scope's register of its DisposeCapability, while it is compiled
    uint32_t parent;
    uint32_t function;          // the function or script scope that holds it
    uint32_t node;
    uint32_t varTarget;         // a sloppy eval's caller's var scope, which takes its vars, or kJsNone for the global
    uint32_t environmentSize;
    RawArray<uint32_t> bindings;
    JsHashTable names;               // a binding's name plus one to the first binding of the name
    RawArray<uint32_t> hoisted;      // the names of the vars that hoist out of a block through it
    uint32_t blockFunctions;         // a var scope's first block function, which chains the others, or kJsNone
    uint32_t lastBlockFunction;      // and its last, which a new one follows
};

// The jumps that wait for a target that is not known yet.
struct Patch {
    uint32_t at;                // the operand to set
};

// A construct that a break, continue or return leaves.
enum {
    ContextKind_Loop,
    ContextKind_Switch,
    ContextKind_Label,          // a labeled statement that is not a loop
    ContextKind_Environment,    // a scope with an environment, which leaving pops
    ContextKind_Try,            // a try statement, whose handlers do not cover the code that leaves it
    ContextKind_Iterator,       // a for-of loop's iterator, which leaving the loop closes, outside the loop's context
    ContextKind_Dispose,        // a scope with using declarations, which leaving disposes of their resources
};
typedef uint8_t ContextKind;

struct Context {
    ContextKind kind;
    uint32_t labelStart;        // the labels of a loop or a statement, in the compiler's labels
    uint32_t labelCount;
    RawArray<Patch> breaks;
    RawArray<Patch> continues;
    uint32_t finallyNode;       // a try's finally block, or kJsNone
    uint32_t tryIndex;          // a try's or an iterator's record in the compiler's tries
    uint32_t iterator;          // an iterator's register, or a disposing scope's DisposeCapability's
    uint32_t done = kJsNone;    // a pattern's register that is true once its iterator is done, which leaving does not
                                // close then, or kJsNone for a loop's iterator, which leaving closes
    bool async;                 // an iterator of `for await`, whose close awaits
};

// The handler segments of a try statement that is being compiled.
struct TryRecord {
    uint32_t segmentStart;      // the start of the open segment, or kJsNone
    RawArray<JsHandler> segments;
};

// The state of compiling one function.
struct FunctionState {
    JsCode* code;
    uint32_t scope;
    uint32_t nextRegister;      // the first register that temporaries may use
    uint32_t maxRegister;
    uint32_t line;
    bool strict;
    RawArray<Context> contexts;
    RawArray<TryRecord> tries;
    RawArray<uint32_t> labels;  // the labels that the next loop takes
    uint32_t completion;        // the script's completion value's register, or kJsNone in a function
    bool derived;               // the function is a derived constructor, whose return reads its this
    bool inParameters;          // its parameters' defaults and patterns are compiling
    uint32_t formal = kJsNone;  // the position of the parameter whose default or pattern is compiling, or kJsNone
    bool simpleFormal;          // that parameter binds a name alone, which its default cannot read
    RawArray<JsOp> opcodes;     // the op of each instruction, or JsOp_Count for one that holds operands
    uint32_t operands;          // the operands that the last instruction's op has
    JsHashTable constants;      // a constant's bits plus one to its index in the code's constants
    JsHashTable strings;        // a tree's string plus one to the index of its constant

    // Lets go of what the state holds once its function is compiled.
    void reset() {
        contexts.reset();
        constants.reset();
        strings.reset();
    }
};

struct Compiler {
    JsHeap* heap;
    JsRealm* realm;
    const JsTree* tree;
    JsSourceError* error;
    bool failed;
    RawArray<Scope> scopes;
    RawArray<Binding> bindings;
    RawArray<uint32_t> scopeOfNode;     // by node: the scope that the node opens, or kJsNone
    RawArray<uint32_t> chainLinks;      // the jumps of the optional chains that are compiling, innermost last
    RawArray<BlockFunction> blockFunctions;
    JsHashTable blockFunctionOf;                // a block function's FunctionDecl to its index
    JsString* source;
    JsString* PR_NULLABLE text;         // the tree's source, once a function's code holds its source text

    uint32_t nameThis;
    uint32_t nameArguments;
    uint32_t nameWith;
    uint32_t nameNewTarget;
    uint32_t nameFunctionObject;
    uint32_t nameLength;
    uint32_t nameDefaultBinding;        // *default*, an anonymous default export's binding
    uint32_t nameDefaultExport;         // default
    uint32_t nameEvalVars;              // a function's object of its direct evals' vars (BindingKind_EvalVars)
    JsModuleInfo* moduleInfo;           // what a module imports and exports

    bool fail(PrStringView message, uint32_t line, PrJsErrorKind kind = PrJsErrorKind_SyntaxError) {
        if (!failed) {
            failed = true;
            prRawStringReplace(&error->message, message);
            error->line = line;
            error->kind = kind;
        }
        return false;
    }

    const JsNode& at(uint32_t index) const {
        return tree->nodes.data[index];
    }

    uint32_t item(const JsNode& node, uint32_t i) const {
        return tree->lists.data[node.listStart + i];
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Scopes

    uint32_t addScope(ScopeKind kind, uint32_t parent, uint32_t node) {
        Scope scope = {};
        scope.kind = kind;
        scope.parent = parent;
        scope.node = node;
        uint32_t index = scopes.count;
        bool top = kind == ScopeKind_Function || kind == ScopeKind_Script || kind == ScopeKind_Module ||
            kind == ScopeKind_Eval || kind == ScopeKind_Body;
        scope.function = top ? index : scopes.data[parent].function;
        scope.varTarget = kJsNone;
        scope.blockFunctions = kJsNone;
        scope.lastBlockFunction = kJsNone;
        scopes.push(scope);
        if (node != kJsNone)
            scopeOfNode.data[node] = index;
        return index;
    }

    uint32_t findBinding(uint32_t scope, uint32_t name) const {
        const Scope& s = scopes.data[scope];
        uint32_t found = s.names.find(uintptr_t(name) + 1);
        return found != kArrayMissing ? s.names.values.data[found] : kJsNone;
    }

    // Adds a binding to a scope, which finds it by its name unless an earlier one has the name.
    void addBinding(uint32_t scope, uint32_t binding) {
        Scope& s = scopes.data[scope];
        s.bindings.push(binding);
        s.names.findOrInsert(uintptr_t(bindings.data[binding].name) + 1, binding);
    }

    uint32_t declare(uint32_t scope, uint32_t name, BindingKind kind, uint32_t line) {
        // A lexical name cannot be a var's that hoists through its block.
        if (kind == BindingKind_Let || kind == BindingKind_Const) {
            const RawArray<uint32_t>& hoisted = scopes.data[scope].hoisted;
            for (uint32_t i = 0; i < hoisted.count; ++i) {
                if (hoisted.data[i] == name) {
                    fail("a name is declared twice", line);
                    break;
                }
            }
        }
        uint32_t existing = findBinding(scope, name);
        if (existing != kJsNone) {
            Binding& b = bindings.data[existing];
            // A parameter, a function or a lexical declaration named arguments takes the place of the arguments object,
            // which a var of the name keeps (ecma262/#sec-functiondeclarationinstantiation).
            if (b.kind == BindingKind_Arguments && kind != BindingKind_Var) {
                b.kind = kind;
                return existing;
            }
            // An import is as lexical as a let, and so is a function of a module's top level
            // (ecma262/#sec-module-semantics-static-semantics-early-errors).
            bool module = scopes.data[scope].kind == ScopeKind_Module;
            bool lexical = kind == BindingKind_Let || kind == BindingKind_Const || kind == BindingKind_Import ||
                (module && kind == BindingKind_Function);
            bool existingLexical = b.kind == BindingKind_Let || b.kind == BindingKind_Const ||
                b.kind == BindingKind_Import || (module && b.kind == BindingKind_Function);
            if (lexical || existingLexical) {
                fail("a name is declared twice", line);
                return existing;
            }
            if (kind == BindingKind_Function)
                b.kind = BindingKind_Function;
            return existing;
        }
        Binding binding = {};
        binding.name = name;
        binding.kind = kind;
        binding.scope = scope;
        // A module's bindings live in its environment, where other modules' imports read them.
        binding.captured = scopes.data[scope].kind == ScopeKind_Module && kind != BindingKind_Import;
        binding.location = kJsNone;
        binding.formal = kJsNone;
        binding.initializedBy = kJsNone;
        binding.referencedEarly = false;
        bindings.push(binding);
        addBinding(scope, bindings.count - 1);
        return bindings.count - 1;
    }

    // Declares the names of a var, hoisted to the function, or of a lexical declaration in the block.
    void declareVar(const JsNode& var, uint32_t scope) {
        BindingKind kind = BindingKind_Const;
        if (var.op == JsDeclaration_Var)
            kind = BindingKind_Var;
        else if (var.op == JsDeclaration_Let)
            kind = BindingKind_Let;
        uint32_t target = kind == BindingKind_Var ? scopes.data[scope].function : scope;
        if (var.op == JsDeclaration_Using || var.op == JsDeclaration_AwaitUsing) {
            scopes.data[target].disposes = true;
            if (var.op == JsDeclaration_AwaitUsing)
                scopes.data[target].disposesAsync = true;
        }
        RawArray<uint32_t> names{};
        for (uint32_t i = 0; i < var.listCount; ++i) {
            const JsNode& declarator = at(item(var, i));
            names.clear();
            jsBoundNames(tree, declarator.first, &names);
            for (uint32_t n = 0; n < names.count; ++n) {
                uint32_t name = names.data[n];
                if (kind == BindingKind_Var) {
                    // A var hoists past blocks, and must not collide with a lexical name of any block it passes, a
                    // block's functions among them.
                    for (uint32_t s = scope; s != target; s = scopes.data[s].parent) {
                        uint32_t found = findBinding(s, name);
                        if (found != kJsNone && bindings.data[found].kind != BindingKind_Var &&
                                bindings.data[found].kind != BindingKind_Catch)
                            fail("a name is declared twice", declarator.line);
                        scopes.data[s].hoisted.push(name);
                    }
                }
                uint32_t binding = declare(target, name, kind, declarator.line);
                if (kind != BindingKind_Var)
                    bindings.data[binding].initializedBy = lastNode(item(var, i));
            }
        }
        names.reset();
    }

    // The node of `index`'s subtree that the parser made last.
    uint32_t lastNode(uint32_t index) const {
        if (index == kJsNone)
            return kJsNone;
        const JsNode& node = at(index);
        uint32_t last = index;
        const uint32_t children[] = {node.first, node.second, node.third, node.fourth};
        for (uint32_t child : children) {
            uint32_t found = lastNode(child);
            if (found != kJsNone && found > last)
                last = found;
        }
        for (uint32_t i = 0; i < node.listCount; ++i) {
            uint32_t found = lastNode(item(node, i));
            if (found != kJsNone && found > last)
                last = found;
        }
        return last;
    }

    // Returns true if reading a lexical binding at `read` cannot meet its temporal dead zone: the binding lives in a
    // register of the reading function, and the read comes after its declaration, in a block that no switch enters past
    // the declaration.
    bool initializedAt(const Binding& b, uint32_t read) const {
        if (b.captured || b.initializedBy == kJsNone || read == kJsNone || read <= b.initializedBy)
            return false;
        uint32_t node = scopes.data[b.scope].node;
        return node == kJsNone || at(node).kind != JsNodeKind_Switch;
    }

    // The Identifier that a parameter binds directly, alone or with a default, or kJsNone for a pattern.
    uint32_t simpleParameter(uint32_t param) const {
        uint32_t target = at(param).kind == JsNodeKind_Default ? at(param).first : param;
        return at(target).kind == JsNodeKind_Identifier ? target : kJsNone;
    }

    // ContainsExpression (ecma262/#sec-static-semantics-containsexpression) of a parameter or a pattern of one: a
    // default, or a computed key.
    bool containsExpression(uint32_t index) const {
        if (index == kJsNone)
            return false;
        const JsNode& node = at(index);
        if (node.kind == JsNodeKind_Default || (node.flags & JsNodeFlag_Computed) != 0)
            return true;
        if (node.kind == JsNodeKind_Rest)
            return containsExpression(node.first);
        if (node.kind == JsNodeKind_Property)
            return containsExpression(node.second);
        if (node.kind != JsNodeKind_ArrayPattern && node.kind != JsNodeKind_ObjectPattern)
            return false;
        for (uint32_t i = 0; i < node.listCount; ++i) {
            if (containsExpression(item(node, i)))
                return true;
        }
        return false;
    }

    // Returns true if a function's parameters have expressions, which give its body's vars a scope of their own.
    bool parameterExpressions(const JsNode& function) const {
        for (uint32_t i = 0; i < function.listCount; ++i) {
            if (containsExpression(item(function, i)))
                return true;
        }
        return false;
    }

    // Declares a function's scope, its parameters and its body's names. A function expression's name binds the function
    // within it (`bindsOwnName`), and a declaration's binds where the declaration is.
    void declareFunction(uint32_t index, uint32_t scope, bool bindsOwnName) {
        const JsNode& node = at(index);
        uint32_t function = addScope(ScopeKind_Function, scope, index);
        scopes.data[function].arrow = (node.flags & JsNodeFlag_Arrow) != 0;
        scopes.data[function].method = (node.flags & JsNodeFlag_Method) != 0;
        scopes.data[function].derived = (node.flags & JsNodeFlag_Derived) != 0;
        // A field's initializer is a concise method; a static block is a method with a body.
        scopes.data[function].field = isFieldInitializer(node);
        scopes.data[function].strict = (node.flags & JsNodeFlag_Strict) != 0 || strictAt(scope);
        if (!scopes.data[function].arrow) {
            declare(function, nameThis, BindingKind_This, node.line);
            declare(function, nameArguments, BindingKind_Arguments, node.line);
            declare(function, nameNewTarget, BindingKind_NewTarget, node.line);
            declare(function, nameFunctionObject, BindingKind_FunctionObject, node.line);
        }
        // A parameter of a name binds its argument's register, and a pattern's names bind registers of their own.
        RawArray<uint32_t> names{};
        for (uint32_t i = 0; i < node.listCount; ++i) {
            uint32_t param = item(node, i);
            names.clear();
            jsBoundNames(tree, param, &names);
            bool simple = simpleParameter(param) != kJsNone;
            for (uint32_t n = 0; n < names.count; ++n) {
                uint32_t binding = declare(function, names.data[n], BindingKind_Parameter, at(param).line);
                bindings.data[binding].parameter = simple ? i : kJsNone;
                bindings.data[binding].formal = i;
            }
            declareIn(param, function);
        }
        names.reset();
        uint32_t varScope = function;
        if (node.first != kJsNone && at(node.first).kind == JsNodeKind_Block) {
            const JsNode& body = at(node.first);
            if (parameterExpressions(node)) {
                varScope = addScope(ScopeKind_Body, function, node.first);
                scopes.data[varScope].strict = scopes.data[function].strict;
            }
            for (uint32_t i = 0; i < body.listCount; ++i)
                declareIn(item(body, i), varScope);
        } else {
            declareIn(node.first, function);
        }
        hoistBlockFunctions(varScope);
        // A var named arguments in a body apart from the parameters starts as the arguments object
        // (ecma262/#sec-functiondeclarationinstantiation, step 28), which the function then makes.
        uint32_t argumentsVar = varScope != function ? findBinding(varScope, nameArguments) : kJsNone;
        uint32_t argumentsObject = findBinding(function, nameArguments);
        if (argumentsVar != kJsNone && bindings.data[argumentsVar].kind == BindingKind_Var && argumentsObject != kJsNone &&
                bindings.data[argumentsObject].kind == BindingKind_Arguments)
            bindings.data[argumentsObject].used = true;
        // A named function expression's name binds itself in a scope around the function's, which the function's own
        // declarations of the name shadow.
        if (bindsOwnName && node.name != kJsNone && findBinding(function, node.name) == kJsNone)
            declare(function, node.name, BindingKind_Callee, node.line);
    }

    // Returns true if a block function's var would collide with a binding of its name, and stays in its block instead
    // (ecma262/#sec-block-level-function-declarations-web-legacy-compatibility-semantics): a lexical declaration of a
    // block that it hoists past, or one of its var scope's, a parameter, or the arguments object. A sloppy eval's var
    // yields to any binding between the eval and its caller's var scope, and to a lexical declaration of that scope,
    // whose var environment would not hold it.
    bool blockFunctionCollides(const BlockFunction& candidate, uint32_t varScope) const {
        uint32_t name = candidate.name;
        for (uint32_t s = scopes.data[candidate.block].parent; s != varScope; s = scopes.data[s].parent) {
            uint32_t found = findBinding(s, name);
            if (found != kJsNone && bindings.data[found].kind != BindingKind_Catch)
                return true;
        }
        uint32_t found = findBinding(varScope, name);
        if (found != kJsNone) {
            BindingKind kind = bindings.data[found].kind;
            if (isLexical(bindings.data[found]) || kind == BindingKind_Parameter || kind == BindingKind_Arguments)
                return true;
        }
        const Scope& target = scopes.data[varScope];
        // A body apart from its parameters still yields to them.
        uint32_t parameter = target.kind == ScopeKind_Body ? findBinding(target.parent, name) : kJsNone;
        if (parameter != kJsNone && (bindings.data[parameter].kind == BindingKind_Parameter ||
                bindings.data[parameter].kind == BindingKind_Arguments))
            return true;
        if (target.kind != ScopeKind_Eval)
            return false;
        for (uint32_t s = target.parent; s != kJsNone && s != target.varTarget; s = scopes.data[s].parent) {
            if (scopes.data[s].kind == ScopeKind_Script)
                break;
            if (scopes.data[s].kind != ScopeKind_With && findBinding(s, name) != kJsNone)
                return true;
        }
        uint32_t outer = target.varTarget != kJsNone ? findBinding(target.varTarget, name) : kJsNone;
        return outer != kJsNone && isLexical(bindings.data[outer]);
    }

    // Weighs the sloppy block functions of a function's, a script's or an eval's code once its declarations are known:
    // each that does not collide (blockFunctionCollides) gives its var its value, which a function gets as a binding if
    // it has none of the name. A script's var is the global object's property, and a sloppy eval's its caller's var.
    void hoistBlockFunctions(uint32_t varScope) {
        const Scope& target = scopes.data[varScope];
        for (uint32_t i = target.blockFunctions; i != kJsNone; i = blockFunctions.data[i].next) {
            BlockFunction& candidate = blockFunctions.data[i];
            if (candidate.decided)
                continue;
            candidate.decided = true;
            if (blockFunctionCollides(candidate, varScope))
                continue;
            candidate.hoisted = true;
            uint32_t found = findBinding(varScope, candidate.name);
            uint32_t line = at(candidate.declaration).line;
            if (target.kind == ScopeKind_Function || target.kind == ScopeKind_Body)
                candidate.var = found != kJsNone ? found : declare(varScope, candidate.name, BindingKind_Var, line);
            else if (target.kind == ScopeKind_Eval && target.varTarget != kJsNone && found == kJsNone)
                declare(varScope, candidate.name, BindingKind_Var, line);
        }
    }

    // The block function of a FunctionDecl that gives its var its value, or null.
    const BlockFunction* PR_NULLABLE hoistedBlockFunction(uint32_t declaration) const {
        uint32_t found = blockFunctionOf.find(declaration);
        if (found == kArrayMissing)
            return nullptr;
        const BlockFunction& candidate = blockFunctions.data[blockFunctionOf.values.data[found]];
        return candidate.hoisted ? &candidate : nullptr;
    }

    // Declares a function declaration's name where it stands, and its function: at a function's, a script's, a module's
    // or an eval's top level, a var's binding, and in a block, a lexical one, which a sloppy block's function that
    // `annexB` allows also gives a var of its name (hoistBlockFunctions).
    void declareFunctionDeclaration(uint32_t index, uint32_t scope, bool annexB) {
        const JsNode& node = at(index);
        const JsNode& function = at(node.first);
        const Scope& s = scopes.data[scope];
        bool topLevel = s.kind == ScopeKind_Function || s.kind == ScopeKind_Script || s.kind == ScopeKind_Module ||
            s.kind == ScopeKind_Eval || s.kind == ScopeKind_Body;
        if (topLevel) {
            declare(scope, function.name, BindingKind_Function, node.line);
            declareFunction(node.first, scope, false);
            return;
        }
        bool sloppy = !strictAt(scope) && (function.flags & (JsNodeFlag_Generator | JsNodeFlag_Async)) == 0;
        uint32_t existing = findBinding(scope, function.name);
        if (existing == kJsNone || !sloppy || !bindings.data[existing].sloppyFunction) {
            declare(scope, function.name, BindingKind_Let, node.line);
            Binding& b = bindings.data[findBinding(scope, function.name)];
            b.kind = BindingKind_Function;
            b.sloppyFunction = sloppy;
        }
        if (sloppy && annexB) {
            // Its var scope chains it, and its declaration finds it.
            uint32_t at = blockFunctions.count;
            blockFunctions.push({
                .declaration = index,
                .block = scope,
                .name = function.name,
                .var = kJsNone,
                .next = kJsNone,
            });
            Scope& varScope = scopes.data[s.function];
            if (varScope.lastBlockFunction != kJsNone)
                blockFunctions.data[varScope.lastBlockFunction].next = at;
            else
                varScope.blockFunctions = at;
            varScope.lastBlockFunction = at;
            *blockFunctionOf.findOrInsert(index, 0) = at;
        }
        declareFunction(node.first, scope, false);
    }

    // The first pass: the scopes that `index` opens and their declarations, within `scope`.
    void declareIn(uint32_t index, uint32_t scope) {
        if (index == kJsNone || failed)
            return;
        const JsNode& node = at(index);
        if (jsStackPassed(heap)) {
            fail("Maximum call stack size exceeded", node.line, PrJsErrorKind_RangeError);
            return;
        }
        // A chain of binary or logical operators, which nests on its left, is walked by a loop, as expression()
        // compiles it: its innermost left operand, and then each right operand outward.
        if (node.kind == JsNodeKind_Binary || node.kind == JsNodeKind_Logical) {
            RawArray<uint32_t> spine{};
            for (uint32_t at = index; this->at(at).kind == JsNodeKind_Binary || this->at(at).kind == JsNodeKind_Logical;
                    at = this->at(at).first)
                spine.push(at);
            declareIn(this->at(spine.last()).first, scope);
            for (uint32_t i = spine.count; i-- > 0;)
                declareIn(this->at(spine.data[i]).second, scope);
            spine.reset();
            return;
        }
        switch (node.kind) {
            case JsNodeKind_Program: {
                bool module = (node.flags & JsNodeFlag_Module) != 0;
                uint32_t script = addScope(module ? ScopeKind_Module : ScopeKind_Script, kJsNone, index);
                scopes.data[script].strict = (node.flags & JsNodeFlag_Strict) != 0;
                for (uint32_t i = 0; i < node.listCount; ++i)
                    declareIn(item(node, i), script);
                hoistBlockFunctions(script);
                return;
            }
            case JsNodeKind_Import:
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    const JsNode& specifier = at(item(node, i));
                    uint32_t binding = declare(scope, specifier.name, BindingKind_Import, specifier.line);
                    bindings.data[binding].entry = moduleInfo->imports.count;
                    uint32_t imported = (specifier.flags & JsNodeFlag_Star) != 0 ? kJsNone : specifier.string;
                    moduleInfo->imports.push({node.op, imported, specifier.name});
                }
                return;
            case JsNodeKind_Export:
                declareExport(index, scope);
                return;
            case JsNodeKind_Function:
                declareFunction(index, scope, true);
                return;
            case JsNodeKind_ClassDecl: {
                uint32_t binding = declare(scope, at(node.first).name, BindingKind_Let, node.line);
                bindings.data[binding].initializedBy = lastNode(index);
                declareIn(node.first, scope);
                return;
            }
            case JsNodeKind_Class: {
                // A class's scope holds its own name, which its methods see as a constant.
                uint32_t block = addScope(ScopeKind_Block, scope, index);
                if (node.name != kJsNone)
                    declare(block, node.name, BindingKind_Const, node.line);
                // Its private names, one binding for a getter and setter that share one.
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    const JsNode& element = at(item(node, i));
                    if ((element.flags & JsNodeFlag_Private) == 0)
                        continue;
                    uint32_t name = at(element.first).name;
                    if (findBinding(block, name) == kJsNone)
                        declare(block, name, BindingKind_Const, element.line);
                }
                declareIn(node.first, block);
                declareIn(node.second, block);
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    const JsNode& element = at(item(node, i));
                    if ((element.flags & JsNodeFlag_Computed) != 0)
                        declareIn(element.first, block);
                    declareIn(element.second, block);
                }
                return;
            }
            case JsNodeKind_FunctionDecl:
                declareFunctionDeclaration(index, scope, true);
                return;
            case JsNodeKind_Labeled: {
                // A labelled function is a declaration of the list that its labels stand in, which Annex B gives no var
                // of its name (ecma262/#sec-block-level-function-declarations-web-legacy-compatibility-semantics).
                uint32_t item = node.first;
                while (item != kJsNone && at(item).kind == JsNodeKind_Labeled)
                    item = at(item).first;
                if (item != kJsNone && at(item).kind == JsNodeKind_FunctionDecl)
                    declareFunctionDeclaration(item, scope, false);
                else
                    declareIn(item, scope);
                return;
            }
            case JsNodeKind_Var:
                declareVar(node, scope);
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    declareIn(at(item(node, i)).first, scope);
                    declareIn(at(item(node, i)).second, scope);
                }
                return;
            case JsNodeKind_Block: {
                uint32_t block = addScope(ScopeKind_Block, scope, index);
                for (uint32_t i = 0; i < node.listCount; ++i)
                    declareIn(item(node, i), block);
                return;
            }
            case JsNodeKind_For:
            case JsNodeKind_ForIn:
            case JsNodeKind_ForOf: {
                uint32_t loop = scope;
                if (node.first != kJsNone && at(node.first).kind == JsNodeKind_Var &&
                        at(node.first).op != JsDeclaration_Var) {
                    loop = addScope(ScopeKind_Block, scope, index);
                    scopes.data[loop].perIteration = true;
                }
                declareIn(node.first, loop);
                // ForIn/OfHeadEvaluation evaluates the object in an environment of the head's names, uninitialized
                // until each iteration binds them: a reference in the object meets their temporal dead zone.
                if (loop != scope && node.kind != JsNodeKind_For) {
                    const Scope& head = scopes.data[loop];
                    for (uint32_t i = 0; i < head.bindings.count; ++i)
                        bindings.data[head.bindings.data[i]].initializedBy = lastNode(node.second);
                }
                declareIn(node.second, loop);
                declareIn(node.third, loop);
                declareIn(node.fourth, loop);
                return;
            }
            case JsNodeKind_Try: {
                declareIn(node.first, scope);
                if (node.second != kJsNone) {
                    uint32_t handler = addScope(ScopeKind_Block, scope, index);
                    // A catch parameter of a name is one that a var may redeclare, as Annex B lets it, and the names of
                    // a pattern are lexical.
                    bool simple = node.fourth != kJsNone && at(node.fourth).kind == JsNodeKind_Identifier;
                    RawArray<uint32_t> names{};
                    jsBoundNames(tree, node.fourth, &names);
                    for (uint32_t n = 0; n < names.count; ++n)
                        declare(handler, names.data[n], simple ? BindingKind_Catch : BindingKind_Let, node.line);
                    names.reset();
                    declareIn(node.fourth, handler);
                    declareIn(node.second, handler);
                    // The block's lexical declarations, its functions among them, cannot take a parameter's name
                    // (ecma262/#sec-try-statement-static-semantics-early-errors).
                    uint32_t block = node.second != kJsNone ? scopeOfNode.data[node.second] : kJsNone;
                    for (uint32_t i = 0; block != kJsNone && i < scopes.data[block].bindings.count; ++i) {
                        const Binding& b = bindings.data[scopes.data[block].bindings.data[i]];
                        if ((isLexical(b) || b.kind == BindingKind_Function) && findBinding(handler, b.name) != kJsNone)
                            fail("a catch's block declares its parameter's name", node.line);
                    }
                }
                declareIn(node.third, scope);
                return;
            }
            case JsNodeKind_Switch: {
                declareIn(node.first, scope);
                uint32_t block = addScope(ScopeKind_Block, scope, index);
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    const JsNode& clause = at(item(node, i));
                    declareIn(clause.first, block);
                    for (uint32_t j = 0; j < clause.listCount; ++j)
                        declareIn(item(clause, j), block);
                }
                return;
            }
            case JsNodeKind_With: {
                declareIn(node.first, scope);
                uint32_t with = addScope(ScopeKind_With, scope, index);
                declare(with, nameWith, BindingKind_With, node.line);
                declareIn(node.second, with);
                return;
            }
            default:
                break;
        }
        // Any other node: its children, in the same scope.
        declareIn(node.first, scope);
        declareIn(node.second, scope);
        declareIn(node.third, scope);
        declareIn(node.fourth, scope);
        for (uint32_t i = 0; i < node.listCount; ++i)
            declareIn(item(node, i), scope);
    }

    // Declares what an export declares: its declaration's names, or a default export's binding, which an anonymous
    // default takes as *default* (ecma262/#sec-static-semantics-boundnames).
    void declareExport(uint32_t index, uint32_t scope) {
        const JsNode& node = at(index);
        if (node.first == kJsNone)
            return;
        const JsNode& exported = at(node.first);
        bool anonymous = (node.flags & JsNodeFlag_Default) != 0 &&
            (exported.kind == JsNodeKind_FunctionDecl || exported.kind == JsNodeKind_ClassDecl) &&
            at(exported.first).name == kJsNone;
        if ((node.flags & JsNodeFlag_Default) == 0 || (exported.kind != JsNodeKind_FunctionDecl &&
                exported.kind != JsNodeKind_ClassDecl && !anonymous)) {
            if ((node.flags & JsNodeFlag_Default) != 0) {
                // export default AssignmentExpression: a constant of the expression's value.
                declare(scope, nameDefaultBinding, BindingKind_Const, node.line);
            }
            declareIn(node.first, scope);
            return;
        }
        if (!anonymous) {
            declareIn(node.first, scope);
            return;
        }
        if (exported.kind == JsNodeKind_FunctionDecl) {
            declare(scope, nameDefaultBinding, BindingKind_Function, node.line);
            declareFunction(exported.first, scope, false);
        } else {
            uint32_t binding = declare(scope, nameDefaultBinding, BindingKind_Let, node.line);
            bindings.data[binding].initializedBy = lastNode(node.first);
            declareIn(exported.first, scope);
        }
    }

    // An object whose properties a reference checks before the binding that it finds, by the binding that holds the
    // object: a with's object, which a call of its property receives, or a function's vars of its direct evals
    // (BindingKind_EvalVars), which a call does not.
    struct ObjectScope {
        uint32_t binding;
        bool receives;
    };

    // What a reference to a name finds: its binding, or none for a global, and the objects it passes on the way.
    struct Resolution {
        uint32_t binding;
        RawArray<ObjectScope> withs;    // innermost first
    };

    void resolve(uint32_t scope, uint32_t name, Resolution* out, bool mark) {
        out->binding = kJsNone;
        bool crossed = false;
        for (uint32_t s = scope; s != kJsNone; s = scopes.data[s].parent) {
            const Scope& current = scopes.data[s];
            if (current.kind == ScopeKind_Script)
                break;
            if (current.kind == ScopeKind_With) {
                uint32_t with = findBinding(s, nameWith);
                markObject(with, mark, crossed);
                out->withs.push({with, true});
            } else {
                uint32_t found = findBinding(s, name);
                // A sloppy eval's vars and functions are its caller's var scope's, which a reference finds past it.
                if (found != kJsNone && current.forwardsVars && (bindings.data[found].kind == BindingKind_Var ||
                        bindings.data[found].kind == BindingKind_Function))
                    found = kJsNone;
                bool varScope = current.kind == ScopeKind_Function || current.kind == ScopeKind_Body;
                uint32_t evalVars = varScope ? findBinding(s, nameEvalVars) : kJsNone;
                // A named function expression's own name is in a scope around its vars (ecma262/#sec-runtime-semantics-
                // instantiateordinaryfunctionexpression), so a var of the name that a direct eval declares hides it.
                if (found != kJsNone && evalVars != kJsNone && bindings.data[found].kind == BindingKind_Callee) {
                    markObject(evalVars, mark, crossed);
                    out->withs.push({evalVars, false});
                }
                // `this` and `arguments` of an arrow are its enclosing function's.
                if (found != kJsNone) {
                    if (mark && crossed)
                        bindings.data[found].captured = true;
                    if (mark)
                        bindings.data[found].used = true;
                    out->binding = found;
                    return;
                }
                // A function's direct evals' vars, which none of its own bindings are.
                if (evalVars != kJsNone) {
                    markObject(evalVars, mark, crossed);
                    out->withs.push({evalVars, false});
                }
            }
            if (current.kind == ScopeKind_Function)
                crossed = true;
        }
    }

    void markObject(uint32_t binding, bool mark, bool crossed) {
        if (mark && crossed)
            bindings.data[binding].captured = true;
        if (mark)
            bindings.data[binding].used = true;
    }

    // Returns true if the code of `scope` is strict.
    bool strictAt(uint32_t scope) const {
        return scopes.data[scopes.data[scope].function].strict;
    }

    // The scope whose function takes the vars that a sloppy direct eval at `scope` declares, past the sloppy evals that
    // forward theirs, or kJsNone for the global object.
    uint32_t evalVarScope(uint32_t scope) const {
        uint32_t s = scopes.data[scope].function;
        while (s != kJsNone && scopes.data[s].forwardsVars)
            s = scopes.data[s].varTarget;
        bool function =
            s != kJsNone && (scopes.data[s].kind == ScopeKind_Function || scopes.data[s].kind == ScopeKind_Body);
        return function ? s : kJsNone;
    }

    // A direct eval reaches every binding around it by its name (ecma262/#sec-performeval), so each lives in its
    // scope's environment, and in sloppy code the function that takes the eval's vars holds them in an object of its
    // own.
    void markDirectEval(uint32_t scope, uint32_t line) {
        for (uint32_t s = scope; s != kJsNone && scopes.data[s].kind != ScopeKind_Script; s = scopes.data[s].parent) {
            const Scope& current = scopes.data[s];
            for (uint32_t i = 0; i < current.bindings.count; ++i) {
                Binding& b = bindings.data[current.bindings.data[i]];
                bool forwarded = current.forwardsVars && (b.kind == BindingKind_Var || b.kind == BindingKind_Function);
                if (b.kind == BindingKind_Import || forwarded)
                    continue;
                b.captured = true;
                b.used = true;
            }
        }
        uint32_t function = evalVarScope(scope);
        if (!strictAt(scope) && function != kJsNone && findBinding(function, nameEvalVars) == kJsNone) {
            uint32_t binding = declare(function, nameEvalVars, BindingKind_EvalVars, line);
            bindings.data[binding].captured = true;
            bindings.data[binding].used = true;
        }
    }

    // Resolves a reference to a name, marking its binding as used, and captured if an inner function reaches it.
    void mark(uint32_t scope, uint32_t name) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, true);
        resolution.withs.reset();
    }

    // The second pass: resolves every reference, marking what inner functions capture. Resolves a declaration's target:
    // each name that it declares, which is no reference, and the references among its defaults and computed keys.
    void resolveTarget(uint32_t index, uint32_t scope) {
        if (index == kJsNone)
            return;
        const JsNode& node = at(index);
        switch (node.kind) {
            case JsNodeKind_Identifier: {
                Resolution resolution = {};
                resolve(scope, node.name, &resolution, true);
                resolution.withs.reset();
                return;
            }
            case JsNodeKind_Default:
                resolveTarget(node.first, scope);
                resolveIn(node.second, scope);
                return;
            case JsNodeKind_Rest:
                resolveTarget(node.first, scope);
                return;
            case JsNodeKind_ArrayPattern:
            case JsNodeKind_ObjectPattern:
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    uint32_t element = item(node, i);
                    if (element != kJsNone && at(element).kind == JsNodeKind_Property) {
                        if ((at(element).flags & JsNodeFlag_Computed) != 0)
                            resolveIn(at(element).first, scope);
                        resolveTarget(at(element).second, scope);
                    } else {
                        resolveTarget(element, scope);
                    }
                }
                return;
            default:
                resolveIn(index, scope);
                return;
        }
    }

    void resolveIn(uint32_t index, uint32_t scope) {
        if (index == kJsNone || failed)
            return;
        const JsNode& node = at(index);
        if (jsStackPassed(heap)) {
            fail("Maximum call stack size exceeded", node.line, PrJsErrorKind_RangeError);
            return;
        }
        // A chain of binary or logical operators, which opens no scope, is walked by a loop, as declareIn walks it.
        if (node.kind == JsNodeKind_Binary || node.kind == JsNodeKind_Logical) {
            RawArray<uint32_t> spine{};
            for (uint32_t at = index; this->at(at).kind == JsNodeKind_Binary || this->at(at).kind == JsNodeKind_Logical;
                    at = this->at(at).first)
                spine.push(at);
            resolveIn(this->at(spine.last()).first, scope);
            for (uint32_t i = spine.count; i-- > 0;)
                resolveIn(this->at(spine.data[i]).second, scope);
            spine.reset();
            return;
        }
        if (node.kind == JsNodeKind_Call && (node.flags & JsNodeFlag_DirectEval) != 0)
            markDirectEval(scope, node.line);
        uint32_t opened = scopeOfNode.data[index];
        bool opens = node.kind != JsNodeKind_Try && node.kind != JsNodeKind_Switch && node.kind != JsNodeKind_With;
        uint32_t inner = opened != kJsNone && opens ? opened : scope;
        switch (node.kind) {
            case JsNodeKind_Identifier:
            case JsNodeKind_This: {
                Resolution resolution = {};
                resolve(scope, node.kind == JsNodeKind_This ? nameThis : node.name, &resolution, true);
                resolution.withs.reset();
                if (node.kind == JsNodeKind_Identifier && resolution.binding != kJsNone) {
                    Binding& b = bindings.data[resolution.binding];
                    if (isLexical(b) && (b.initializedBy == kJsNone || index <= b.initializedBy))
                        b.referencedEarly = true;
                }
                return;
            }
            case JsNodeKind_Var:
                // A declarator's target names what it declares, and only its defaults and computed keys refer.
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    const JsNode& declarator = at(item(node, i));
                    resolveTarget(declarator.first, inner);
                    resolveIn(declarator.second, inner);
                }
                return;
            case JsNodeKind_NewTarget:
                mark(scope, nameNewTarget);
                return;
            case JsNodeKind_Super:
                mark(scope, nameFunctionObject);
                mark(scope, nameThis);
                return;
            case JsNodeKind_SuperCall:
                mark(scope, nameFunctionObject);
                mark(scope, nameNewTarget);
                mark(scope, nameThis);
                for (uint32_t i = 0; i < node.listCount; ++i)
                    resolveIn(item(node, i), scope);
                return;
            case JsNodeKind_Member:
                resolveIn(node.first, scope);
                if ((node.flags & JsNodeFlag_Private) != 0)
                    mark(scope, node.name);
                return;
            case JsNodeKind_PrivateName:
                mark(scope, node.name);
                return;
            case JsNodeKind_Property:
                if ((node.flags & JsNodeFlag_Computed) != 0)
                    resolveIn(node.first, scope);
                resolveIn(node.second, scope);
                return;
            case JsNodeKind_Function:
                for (uint32_t i = 0; i < node.listCount; ++i)
                    resolveIn(item(node, i), opened);
                if (node.first != kJsNone && at(node.first).kind == JsNodeKind_Block) {
                    // The body of a function whose parameters have expressions is a scope of its own, as compiling it
                    // enters (enterBody).
                    const JsNode& body = at(node.first);
                    uint32_t bodyScope = scopeOfNode.data[node.first] != kJsNone ? scopeOfNode.data[node.first] : opened;
                    for (uint32_t i = 0; i < body.listCount; ++i)
                        resolveIn(item(body, i), bodyScope);
                } else {
                    resolveIn(node.first, opened);
                }
                return;
            case JsNodeKind_Try:
                resolveIn(node.first, scope);
                resolveIn(node.fourth, opened != kJsNone ? opened : scope);
                resolveIn(node.second, opened != kJsNone ? opened : scope);
                resolveIn(node.third, scope);
                return;
            case JsNodeKind_Switch: {
                resolveIn(node.first, scope);
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    const JsNode& clause = at(item(node, i));
                    resolveIn(clause.first, opened);
                    for (uint32_t j = 0; j < clause.listCount; ++j)
                        resolveIn(item(clause, j), opened);
                }
                return;
            }
            case JsNodeKind_With:
                resolveIn(node.first, scope);
                resolveIn(node.second, opened);
                return;
            case JsNodeKind_Break:
            case JsNodeKind_Continue:
            case JsNodeKind_Labeled:
                resolveIn(node.first, scope);
                return;
            case JsNodeKind_Import:
                return;
            case JsNodeKind_Export:
                // An export of the module's own names refers to its bindings.
                if ((node.flags & JsNodeFlag_From) == 0) {
                    for (uint32_t i = 0; i < node.listCount; ++i)
                        mark(scope, at(item(node, i)).name);
                }
                resolveIn(node.first, scope);
                return;
            default:
                break;
        }
        resolveIn(node.first, inner);
        resolveIn(node.second, inner);
        resolveIn(node.third, inner);
        resolveIn(node.fourth, inner);
        for (uint32_t i = 0; i < node.listCount; ++i)
            resolveIn(item(node, i), inner);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Emitting

    FunctionState* f;

    // Begins an instruction of `op`, whose operands the emits after it give.
    void emitOp(JsOp op) {
        f->code->instructions.push({});
        f->code->lines.push(f->line);
        f->opcodes.push(op);
        f->operands = 0;
    }

    // Adds an operand to the instruction that emitOp began. Past the fourth, the operands go in an instruction that
    // follows it and only holds them.
    void emit(uint32_t operand) {
        if (f->operands != 0 && f->operands % 4 == 0) {
            f->code->instructions.push({});
            f->code->lines.push(f->line);
            f->opcodes.push(JsOp_Count);
        }
        *jsOperand(&f->code->instructions.last(), f->operands % 4) = operand;
        ++f->operands;
    }

    void emit1(JsOp op, uint32_t a) {
        emitOp(op);
        emit(a);
    }

    void emit2(JsOp op, uint32_t a, uint32_t b) {
        emitOp(op);
        emit(a);
        emit(b);
    }

    void emit3(JsOp op, uint32_t a, uint32_t b, uint32_t c) {
        emitOp(op);
        emit(a);
        emit(b);
        emit(c);
    }

    // The location of the operand that was emitted last, which patch writes: its instruction, then its field.
    uint32_t lastOperand() const {
        return (f->code->instructions.count - 1) * 4 + (f->operands - 1) % 4;
    }

    void patch(uint32_t location, uint32_t value) {
        *jsOperand(&f->code->instructions.data[location / 4], location % 4) = value;
    }

    // Sets each instruction's handler, and makes each jump's target a distance from the jump, once the code is whole.
    void finishCode(JsCode* code, const RawArray<JsOp>& opcodes) {
        for (uint32_t i = 0; i < code->instructions.count; ++i) {
            JsInstruction* instruction = &code->instructions.data[i];
            JsOp op = opcodes.data[i];
            instruction->handler = jsOpHandler(op);
            uint32_t field = jsJumpField(op);
            if (field != kJsNone) {
                uint32_t* target = jsOperand(instruction, field);
                *target = uint32_t(int32_t(*target) - int32_t(i));
            }
        }
    }

    // A global read, with a cache of its own (JsGlobalCache).
    void emitGetGlobal(JsOp op, uint32_t dst, uint32_t name) {
        emit2(op, dst, name);
        emit(f->code->globalCaches.count);
        f->code->globalCaches.push({});
    }

    // A property read, with a cache of its own (JsPropertyCache).
    void emitGetProp(uint32_t dst, uint32_t object, uint32_t name) {
        emit3(JsOp_GetProp, dst, object, name);
        emit(f->code->caches.count);
        f->code->caches.push({});
    }

    // A property store by name, JsOp_SetProp or JsOp_DefineNamedField, with a cache of its own (JsStoreCache).
    void emitStore(JsOp op, uint32_t object, uint32_t name, uint32_t src) {
        emit3(op, object, name, src);
        emit(f->code->storeCaches.count);
        f->code->storeCaches.push({});
    }

    uint32_t here() const {
        return f->code->instructions.count;
    }

    // Emits a jump whose target is set later, and returns the location of its target.
    uint32_t jump(JsOp op, uint32_t condition = kJsNone) {
        emitOp(op);
        if (condition != kJsNone)
            emit(condition);
        emit(0);
        return lastOperand();
    }

    // Evaluates a condition and jumps, to a target set later, if it is `when`. Returns the location of the target. A
    // strict equality or a relational comparison and its jump are one instruction, which makes no boolean.
    uint32_t jumpOn(uint32_t scope, uint32_t test, bool when) {
        const JsNode& node = at(test);
        JsOp fused = JsOp_Count;
        if (node.kind == JsNodeKind_Binary && at(node.first).kind != JsNodeKind_PrivateName) {
            switch (node.op) {
                case JsToken_StrictEqual:
                    fused = when ? JsOp_JumpIfStrictEq : JsOp_JumpUnlessStrictEq;
                    break;
                case JsToken_StrictNotEqual:
                    fused = when ? JsOp_JumpIfStrictNe : JsOp_JumpUnlessStrictNe;
                    break;
                case JsToken_Less:
                    fused = when ? JsOp_JumpIfLt : JsOp_JumpUnlessLt;
                    break;
                case JsToken_LessEqual:
                    fused = when ? JsOp_JumpIfLe : JsOp_JumpUnlessLe;
                    break;
                case JsToken_Greater:
                    fused = when ? JsOp_JumpIfGt : JsOp_JumpUnlessGt;
                    break;
                case JsToken_GreaterEqual:
                    fused = when ? JsOp_JumpIfGe : JsOp_JumpUnlessGe;
                    break;
                default:
                    break;
            }
        }
        if (fused == JsOp_Count)
            return jump(when ? JsOp_JumpIfTrue : JsOp_JumpIfFalse, value(scope, test, temp()));
        uint32_t a = stable(scope, node.first, temp(), node.second);
        uint32_t b = value(scope, node.second, temp());
        setLine(test);
        emitOp(fused);
        emit(a);
        emit(b);
        emit(0);
        return lastOperand();
    }

    void land(uint32_t location) {
        patch(location, here());
    }

    uint32_t temp() {
        uint32_t r = f->nextRegister++;
        if (f->nextRegister > f->maxRegister)
            f->maxRegister = f->nextRegister;
        return r;
    }

    // The index of a constant in the code's constants, which it adds the first time. The table keys a constant by its
    // bits plus one, as it holds no key 0, but for the bits that are all ones, which the constants hold unindexed.
    uint32_t constant(PrJsValue value) {
        JsCode* code = f->code;
        if (value.bits == UINT64_MAX) {
            for (uint32_t i = 0; i < code->constants.count; ++i) {
                if (code->constants.data[i] == value)
                    return i;
            }
            code->constants.push(value);
            return code->constants.count - 1;
        }
        uint32_t* index = f->constants.findOrInsert(value.bits + 1, code->constants.count);
        if (*index == code->constants.count)
            code->constants.push(value);
        return *index;
    }

    uint32_t nodeIndex(const JsNode* node) const {
        return uint32_t(node - tree->nodes.data);
    }

    // The text of one of the tree's strings.
    PrStringView treeText(uint32_t string) const {
        uint32_t start = tree->stringStarts.data[string];
        uint32_t end = string + 1 < tree->stringStarts.count ? tree->stringStarts.data[string + 1] : tree->text.count;
        return {tree->text.data + start, end - start};
    }

    uint32_t stringConstant(uint32_t string) {
        // A literal's string is made once for the function, which each use of it shares.
        uint32_t found = f->strings.find(uintptr_t(string) + 1);
        if (found != kArrayMissing)
            return f->strings.values.data[found];
        uint32_t index = constant(jsCellValue(jsStringFromText(heap, treeText(string))));
        *f->strings.findOrInsert(uintptr_t(string) + 1, index) = index;
        return index;
    }

    // GetTemplateObject (ecma262/#sec-gettemplateobject): a frozen array of a tagged template's cooked strings,
    // undefined where an escape is malformed, whose raw property is a frozen array of its raw strings. The code keeps
    // it as a constant, so each evaluation of the template gives the same object.
    uint32_t templateObject(const JsNode& node) {
        JsObject* cooked = jsArrayCreate(heap, realm, 0);
        JsObject* raw = jsArrayCreate(heap, realm, 0);
        // Each string is a constant first, whose push may move the constants.
        for (uint32_t i = 0; i < node.listCount; i += 2) {
            uint32_t string = at(item(node, i)).string;
            PrJsValue cookedString = kJsUndefined;
            if (string != kJsNone) {
                uint32_t index = stringConstant(string);
                cookedString = f->code->constants.data[index];
            }
            uint32_t rawIndex = stringConstant(at(item(node, i + 1)).string);
            jsArrayPush(cooked, cookedString);
            jsArrayPush(raw, f->code->constants.data[rawIndex]);
        }
        jsSetIntegrityLevel(realm, raw, JsIntegrityLevel_Frozen);
        jsDefineOwn(heap, cooked, jsKeyName(jsNameFromText(heap, "raw")), jsCellValue(raw), 0);
        jsSetIntegrityLevel(realm, cooked, JsIntegrityLevel_Frozen);
        return constant(jsCellValue(cooked));
    }

    uint32_t nameConstant(uint32_t name) {
        return constant(jsCellValue(jsNameString(heap, name)));
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Bindings

    // The environments between `scope` and the scope of a binding that is captured, which is the depth of its slot.
    uint32_t depthTo(uint32_t scope, uint32_t target) const {
        uint32_t depth = 0;
        for (uint32_t s = scope; s != target; s = scopes.data[s].parent) {
            if (scopes.data[s].hasEnvironment)
                ++depth;
        }
        return depth;
    }

    bool isLexical(const Binding& b) const {
        return b.kind == BindingKind_Let || b.kind == BindingKind_Const;
    }

    // Reads a binding into `dst`, checking a lexical binding's temporal dead zone unless the read at the node `read`
    // cannot meet it (initializedAt). Returns true if a parameter's binding is not initialized where the function's
    // parameters are compiling: a later parameter's, or a parameter's of a name alone within its own default, which
    // IteratorBindingInitialization (ecma262/#sec-runtime-semantics-iteratorbindinginitialization) has yet to reach.
    bool parameterUninitialized(const Binding& b) const {
        if (b.kind != BindingKind_Parameter || f == nullptr || f->formal == kJsNone || b.scope != f->scope ||
                b.formal == kJsNone)
            return false;
        return b.formal > f->formal || (b.formal == f->formal && f->simpleFormal);
    }

    // Throws the ReferenceError of a binding read or written in its temporal dead zone.
    void throwUninitialized(const Binding& b) {
        PrRawString message = prRawStringCopy(jsStringView(jsNameString(heap, b.name)));
        prRawStringAppend(&message, " is not initialized");
        emit2(JsOp_ThrowError, constant(jsCellValue(jsStringFromText(heap, prRawStringView(&message)))),
            PrJsErrorKind_ReferenceError);
        prRawStringReset(&message);
    }

    void readBinding(uint32_t scope, uint32_t binding, uint32_t dst, uint32_t read = kJsNone) {
        const Binding& b = bindings.data[binding];
        if (parameterUninitialized(b)) {
            throwUninitialized(b);
            return;
        }
        if (b.kind == BindingKind_Import) {
            emit2(JsOp_GetImport, dst, b.entry);
            return;
        }
        if (b.captured) {
            emitOp(JsOp_GetEnv);
            emit(dst);
            emit(depthTo(scope, b.scope));
            emit(b.location);
        } else if (dst != b.location) {
            emit2(JsOp_Move, dst, b.location);
        }
        if (isLexical(b) && initializedAt(b, read))
            return;
        if (isLexical(b) || b.kind == BindingKind_Function || (b.kind == BindingKind_This && isDerived(b.scope)))
            emit2(JsOp_CheckHole, dst, b.name);
    }

    // Returns true if a function's scope is a derived constructor's, whose this is unbound until super() returns.
    bool isDerived(uint32_t scope) const {
        return scopes.data[scope].kind == ScopeKind_Function && scopes.data[scope].derived;
    }

    // Returns true if `scope` is in an arrow function, which is in the top level's code without a function between. An
    // eval's code is in the arrow that its call is in, whose scope the eval's records leave out when it has no
    // environment.
    bool inArrow(uint32_t scope) const {
        for (uint32_t s = scope; s != kJsNone; s = scopes.data[s].parent) {
            if (scopes.data[s].kind == ScopeKind_Function)
                return scopes.data[s].arrow;
        }
        return evalInArrow;
    }

    bool evalInArrow = false;           // the code is a direct eval's whose call is in an arrow (JsEvalSite::inArrow)

    // Returns true if `scope` is in a module's code, as an eval's code can be.
    bool inModule(uint32_t scope) const {
        for (uint32_t s = scope; s != kJsNone; s = scopes.data[s].parent) {
            if (scopes.data[s].kind == ScopeKind_Module)
                return true;
        }
        return false;
    }

    // Reads the this of the top level's code (ecma262/#sec-getthisenvironment), where no function's binding gives it.
    // The top level's code finds it in its own register. An arrow's register holds its own receiver, so an arrow reads
    // a script's this, its realm's global object, or a module's, undefined. An eval's is its caller's, which is a
    // script's or a module's wherever no function's binding gives it.
    void readTopThis(uint32_t scope, uint32_t dst) {
        if (!inArrow(scope))
            emit2(JsOp_Move, dst, kJsRegisterThis);
        else if (inModule(scope))
            emit1(JsOp_LoadUndefined, dst);
        else
            emit1(JsOp_GlobalThis, dst);
    }

    // Reads a pseudo-binding that every function that is not an arrow has: this, new.target or the function itself.
    void readPseudo(uint32_t scope, uint32_t name, uint32_t dst, bool checked) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, false);
        resolution.withs.reset();
        if (resolution.binding == kJsNone) {
            // The top level's own: its this, and no new.target.
            if (name == nameThis)
                readTopThis(scope, dst);
            else
                emit1(JsOp_LoadUndefined, dst);
            return;
        }
        const Binding& b = bindings.data[resolution.binding];
        if (checked) {
            readBinding(scope, resolution.binding, dst);
        } else if (b.captured) {
            emitOp(JsOp_GetEnv);
            emit(dst);
            emit(depthTo(scope, b.scope));
            emit(b.location);
        } else if (dst != b.location) {
            emit2(JsOp_Move, dst, b.location);
        }
    }

    // Writes `src` to a binding. Initializing a declaration skips the checks of an assignment, as does an assignment at
    // the node `write` that cannot meet the binding's temporal dead zone (initializedAt).
    void writeBinding(uint32_t scope, uint32_t binding, uint32_t src, bool initialize, uint32_t write = kJsNone) {
        const Binding& b = bindings.data[binding];
        if (!initialize && parameterUninitialized(b)) {
            throwUninitialized(b);
            return;
        }
        if (!initialize && (b.kind == BindingKind_Const || b.kind == BindingKind_Import)) {
            uint32_t value = temp();
            readBinding(scope, binding, value);
            f->nextRegister = value;
            emit1(JsOp_ThrowConst, b.name);
            return;
        }
        // A named function expression's own name is immutable: strict code that assigns it throws, and sloppy code's
        // assignment does nothing (ecma262/#sec-declarative-environment-records-setmutablebinding-n-v-s).
        if (!initialize && b.kind == BindingKind_Callee) {
            if (strictAt(scope))
                emit1(JsOp_ThrowConst, b.name);
            return;
        }
        if (!initialize && isLexical(b) && !initializedAt(b, write)) {
            uint32_t value = temp();
            readBinding(scope, binding, value);
            f->nextRegister = value;
        }
        if (b.captured) {
            emitOp(JsOp_SetEnv);
            emit(depthTo(scope, b.scope));
            emit(b.location);
            emit(src);
        } else if (src != b.location) {
            emit2(JsOp_Move, b.location, src);
        }
    }

    // Reads a name into `dst`, as a binding, a global, or a property of an enclosing with's object, where
    // ResolveBinding (ecma262/#sec-resolvebinding) finds it.
    void readName(uint32_t scope, uint32_t name, uint32_t dst, bool typeOf, uint32_t read = kJsNone) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, false);
        RawArray<uint32_t> ends{};
        for (uint32_t i = 0; i < resolution.withs.count; ++i) {
            uint32_t object = temp();
            readBinding(scope, resolution.withs.data[i].binding, object);
            uint32_t has = temp();
            emit3(JsOp_HasProperty, has, object, name);
            uint32_t skip = jump(JsOp_JumpIfFalse, has);
            uint32_t gone = checkStillHeld(name, object, true, dst);
            emitGetProp(dst, object, name);
            if (gone != kJsNone)
                land(gone);
            ends.push(jump(JsOp_Jump));
            land(skip);
            f->nextRegister = object;
        }
        if (resolution.binding != kJsNone)
            readBinding(scope, resolution.binding, dst, read);
        else
            emitGetGlobal(typeOf ? JsOp_TypeofGlobal : JsOp_GetGlobal, dst, name);
        for (uint32_t i = 0; i < ends.count; ++i)
            land(ends.data[i]);
        ends.reset();
        resolution.withs.reset();
    }

    void writeName(uint32_t scope, uint32_t name, uint32_t src, uint32_t line, uint32_t write = kJsNone) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, false);
        RawArray<uint32_t> ends{};
        for (uint32_t i = 0; i < resolution.withs.count; ++i) {
            uint32_t object = temp();
            readBinding(scope, resolution.withs.data[i].binding, object);
            uint32_t has = temp();
            emit3(JsOp_HasProperty, has, object, name);
            uint32_t skip = jump(JsOp_JumpIfFalse, has);
            checkStillHeld(name, object, false, kJsNone);
            emitStore(JsOp_SetProp, object, name, src);
            ends.push(jump(JsOp_Jump));
            land(skip);
            f->nextRegister = object;
        }
        if (resolution.binding != kJsNone) {
            writeBinding(scope, resolution.binding, src, false, write);
        } else {
            emitOp(JsOp_SetGlobal);
            emit(name);
            emit(src);
            emit(f->strict ? JsGlobalSet_Strict : JsGlobalSet_Sloppy);
        }
        (void)line;
        for (uint32_t i = 0; i < ends.count; ++i)
            land(ends.data[i]);
        ends.reset();
        resolution.withs.reset();
    }

    // Resolves a reference to a name, as ResolveBinding (ecma262/#sec-resolvebinding) does before a read or a write
    // evaluates what follows it: where a with's object, or a function's object of its evals' vars, may hold the name,
    // the register that it returns holds the first that does, by HasBinding, or undefined for the name's binding past
    // them. Returns kJsNone where no object may.
    uint32_t resolveWithObject(uint32_t scope, uint32_t name) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, false);
        if (resolution.withs.count == 0)
            return kJsNone;
        uint32_t found = temp();
        emit1(JsOp_LoadUndefined, found);
        RawArray<uint32_t> ends{};
        for (uint32_t i = 0; i < resolution.withs.count; ++i) {
            uint32_t object = temp();
            readBinding(scope, resolution.withs.data[i].binding, object);
            uint32_t has = temp();
            emit3(JsOp_HasProperty, has, object, name);
            uint32_t skip = jump(JsOp_JumpIfFalse, has);
            emit2(JsOp_Move, found, object);
            ends.push(jump(JsOp_Jump));
            land(skip);
            f->nextRegister = object;
        }
        for (uint32_t i = 0; i < ends.count; ++i)
            land(ends.data[i]);
        ends.reset();
        resolution.withs.reset();
        return found;
    }

    // Returns true if a name resolves to the global environment, past any binding, with's object or eval vars.
    bool resolvesToGlobal(uint32_t scope, uint32_t name) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, false);
        bool global = resolution.binding == kJsNone && resolution.withs.count == 0;
        resolution.withs.reset();
        return global;
    }

    // Throws the ReferenceError of a name that resolves to nothing.
    void throwNotDefined(uint32_t name) {
        PrRawString message = prRawStringCopy(jsStringView(jsNameString(heap, name)));
        prRawStringAppend(&message, " is not defined");
        emit2(JsOp_ThrowError, constant(jsCellValue(jsStringFromText(heap, prRawStringView(&message)))),
            PrJsErrorKind_ReferenceError);
        prRawStringReset(&message);
    }

    // Returns true if a name may resolve to a with's object, or a function's eval vars, that holds it.
    bool resolvesThroughWith(uint32_t scope, uint32_t name) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, false);
        bool through = resolution.withs.count != 0;
        resolution.withs.reset();
        return through;
    }

    // The binding of a name past the objects that may hold it, or kJsNone for the global's.
    uint32_t bindingPastObjects(uint32_t scope, uint32_t name) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, false);
        resolution.withs.reset();
        return resolution.binding;
    }

    // Gives the bindings of a scope their registers or slots. Captured bindings take slots of the scope's environment.
    void allocate(uint32_t scope) {
        Scope& s = scopes.data[scope];
        for (uint32_t i = 0; i < s.bindings.count; ++i) {
            Binding& b = bindings.data[s.bindings.data[i]];
            if (b.kind == BindingKind_Import) {
                b.location = kJsNone;
            } else if (b.captured) {
                b.location = s.environmentSize++;
                s.hasEnvironment = true;
            } else if (b.kind == BindingKind_This) {
                b.location = kJsRegisterThis;
            } else if (b.kind == BindingKind_Callee || b.kind == BindingKind_FunctionObject) {
                b.location = kJsRegisterCallee;
            } else if (b.kind == BindingKind_NewTarget) {
                b.location = kJsRegisterNewTarget;
            } else if (b.kind == BindingKind_Parameter && b.parameter != kJsNone) {
                b.location = kJsRegisterFirstParameter + b.parameter;
            } else {
                b.location = temp();
            }
        }
    }

    // Enters a block's scope: its environment, its lexical bindings before their declarations, and its functions.
    void enterScope(uint32_t scope) {
        allocate(scope);
        openScope(scope);
    }

    // Enters a scope whose bindings already have their locations: a for-in's or a for-of's, which its head allocates.
    void openScope(uint32_t scope) {
        const Scope& s = scopes.data[scope];
        if (s.hasEnvironment) {
            emit1(JsOp_PushEnv, s.environmentSize);
            Context context = {.kind = ContextKind_Environment, .finallyNode = kJsNone};
            f->contexts.push(context);
        }
        initializeBindings(scope);
    }

    void leaveScope(uint32_t scope) {
        if (scopes.data[scope].hasEnvironment) {
            emitOp(JsOp_PopEnv);
            f->contexts.last().breaks.reset();
            f->contexts.last().continues.reset();
            f->contexts.pop();
        }
    }

    // Sets a scope's lexical bindings to the hole, and its function declarations to their functions. Gives the scope's
    // lexical bindings their holes, which a read before a declaration throws for. A binding that no reference can meet
    // before its declaration needs none: every read and write of it comes after (initializedAt).
    void initializeBindings(uint32_t scope) {
        const Scope& s = scopes.data[scope];
        uint32_t value = temp();
        bool switchScope = s.node != kJsNone && at(s.node).kind == JsNodeKind_Switch;
        for (uint32_t i = 0; i < s.bindings.count; ++i) {
            const Binding& b = bindings.data[s.bindings.data[i]];
            if (isLexical(b) && !b.captured && !b.referencedEarly && b.initializedBy != kJsNone && !switchScope)
                continue;
            if (isLexical(b) || (b.kind == BindingKind_Function && s.kind == ScopeKind_Block)) {
                if (!b.captured) {
                    emit1(JsOp_LoadHole, b.location);
                } else {
                    emit1(JsOp_LoadHole, value);
                    writeBinding(scope, s.bindings.data[i], value, true);
                }
            }
        }
        f->nextRegister = value;
        hoistFunctions(scope);
    }

    // Compiles the function declarations of a scope's statements, which exist before the statements run, as
    // FunctionDeclarationInstantiation (ecma262/#sec-functiondeclarationinstantiation) and
    // BlockDeclarationInstantiation (ecma262/#sec-blockdeclarationinstantiation) make them.
    void hoistFunctions(uint32_t scope) {
        const Scope& s = scopes.data[scope];
        if (s.node == kJsNone)
            return;
        // The statements whose declarations the scope holds: a body's, a block's, or those of a switch's clauses.
        const JsNode& node = at(s.node);
        RawArray<uint32_t> statements{};
        bool ownBody = node.kind == JsNodeKind_Function && node.first != kJsNone && scopeOfNode.data[node.first] != kJsNone;
        if (node.kind == JsNodeKind_Function && !ownBody) {
            if (node.first != kJsNone && at(node.first).kind == JsNodeKind_Block) {
                for (uint32_t i = 0; i < at(node.first).listCount; ++i)
                    statements.push(item(at(node.first), i));
            }
        } else if (node.kind == JsNodeKind_Block || node.kind == JsNodeKind_Program) {
            for (uint32_t i = 0; i < node.listCount; ++i)
                statements.push(item(node, i));
        } else if (node.kind == JsNodeKind_Switch) {
            for (uint32_t i = 0; i < node.listCount; ++i) {
                const JsNode& clause = at(item(node, i));
                for (uint32_t j = 0; j < clause.listCount; ++j)
                    statements.push(item(clause, j));
            }
        }
        for (uint32_t i = 0; i < statements.count; ++i) {
            // A labelled function is a declaration of the list that its labels stand in
            // (ecma262/#sec-static-semantics-toplevelvarscopeddeclarations).
            uint32_t declaration = statements.data[i];
            while (at(declaration).kind == JsNodeKind_Labeled && at(declaration).first != kJsNone)
                declaration = at(declaration).first;
            // A module's exported functions are its own, and an anonymous default's binding is *default*.
            uint32_t binding = kJsNone;
            if (at(declaration).kind == JsNodeKind_Export && at(declaration).first != kJsNone) {
                const JsNode& exported = at(at(declaration).first);
                bool anonymous = exported.kind == JsNodeKind_FunctionDecl && at(exported.first).name == kJsNone;
                if (anonymous) {
                    nameFunction(exported.first, nameDefaultExport);
                    binding = findBinding(scope, nameDefaultBinding);
                }
                declaration = at(declaration).first;
            }
            const JsNode& statement = at(declaration);
            if (statement.kind != JsNodeKind_FunctionDecl)
                continue;
            uint32_t value = temp();
            compileFunction(statement.first, value);
            const JsNode& function = at(statement.first);
            if (binding != kJsNone) {
                writeBinding(scope, binding, value, true);
            } else if (s.forwardsVars && s.varTarget == kJsNone) {
                emitOp(JsOp_SetGlobal);
                emit(function.name);
                emit(value);
                emit(JsGlobalSet_EvalFunction);
            } else if (s.forwardsVars) {
                writeName(scope, function.name, value, function.line);
            } else if (s.kind == ScopeKind_Script) {
                emitOp(JsOp_SetGlobal);
                emit(function.name);
                emit(value);
                emit(JsGlobalSet_Function);
            } else {
                writeBinding(scope, findBinding(scope, function.name), value, true);
            }
            f->nextRegister = value;
        }
        statements.reset();
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Expressions

    // Compiles an expression and returns the register that holds its value: a local's own register, or `dst`.
    uint32_t value(uint32_t scope, uint32_t index, uint32_t dst) {
        const JsNode& node = at(index);
        if (node.kind == JsNodeKind_Identifier) {
            Resolution resolution = {};
            resolve(scope, node.name, &resolution, false);
            bool local = resolution.withs.count == 0 && resolution.binding != kJsNone;
            resolution.withs.reset();
            if (local) {
                const Binding& b = bindings.data[resolution.binding];
                if (!b.captured && !isLexical(b) && b.kind != BindingKind_Function && b.kind != BindingKind_Import)
                    return b.location;
                if (isLexical(b) && initializedAt(b, index))
                    return b.location;
            }
        }
        expression(scope, index, dst);
        return dst;
    }

    void setLine(uint32_t index) {
        if (index != kJsNone && at(index).line != 0)
            f->line = at(index).line;
    }

    void expression(uint32_t scope, uint32_t index, uint32_t dst) {
        if (failed)
            return;
        const JsNode& node = at(index);
        if (jsStackPassed(heap)) {
            fail("Maximum call stack size exceeded", node.line, PrJsErrorKind_RangeError);
            return;
        }
        setLine(index);
        uint32_t mark = f->nextRegister;
        switch (node.kind) {
            case JsNodeKind_Number:
                emit2(JsOp_Load, dst, constant(jsNumber(node.number)));
                break;
            case JsNodeKind_BigInt:
                emit2(JsOp_Load, dst, constant(jsBigIntFromDigits(heap, treeText(node.string), node.op)));
                break;
            case JsNodeKind_String:
                emit2(JsOp_Load, dst, stringConstant(node.string));
                break;
            case JsNodeKind_RegExp: {
                // The literal's regex, which the parser compiled, is the code's to share with each RegExp it makes.
                PrRegex* regex = tree->regexes.data[uint32_t(node.number)];
                prRegexRetain(regex);
                f->code->regexes.push(regex);
                emit3(JsOp_NewRegExp, dst, stringConstant(node.string), node.op);
                emit(f->code->regexes.count - 1);
                break;
            }
            case JsNodeKind_TemplateObject:
                emit2(JsOp_Load, dst, templateObject(node));
                break;
            case JsNodeKind_Template: {
                emit2(JsOp_Load, dst, stringConstant(at(item(node, 0)).string));
                for (uint32_t i = 1; i < node.listCount; ++i) {
                    uint32_t part = temp();
                    const JsNode& piece = at(item(node, i));
                    if (piece.kind == JsNodeKind_String) {
                        emit2(JsOp_Load, part, stringConstant(piece.string));
                    } else {
                        uint32_t v = value(scope, item(node, i), part);
                        emit2(JsOp_ToString, part, v);
                    }
                    emit3(JsOp_Add, dst, dst, part);
                    f->nextRegister = part;
                }
                break;
            }
            case JsNodeKind_Identifier:
                readName(scope, node.name, dst, false, index);
                break;
            case JsNodeKind_This: {
                Resolution resolution = {};
                resolve(scope, nameThis, &resolution, false);
                resolution.withs.reset();
                if (resolution.binding == kJsNone)
                    readTopThis(scope, dst);
                else
                    readBinding(scope, resolution.binding, dst);
                break;
            }
            case JsNodeKind_Null:
                emit1(JsOp_LoadNull, dst);
                break;
            case JsNodeKind_True:
                emit1(JsOp_LoadTrue, dst);
                break;
            case JsNodeKind_False:
                emit1(JsOp_LoadFalse, dst);
                break;
            case JsNodeKind_Array: {
                uint32_t array = temp();
                emit1(JsOp_NewArray, array);
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    uint32_t element = item(node, i);
                    if (element == kJsNone) {
                        emit1(JsOp_ArrayHole, array);
                        continue;
                    }
                    pushElement(scope, array, element);
                }
                emit2(JsOp_Move, dst, array);
                break;
            }
            case JsNodeKind_Object:
                objectLiteral(scope, node, dst);
                break;
            case JsNodeKind_Function:
                compileFunction(index, dst);
                break;
            case JsNodeKind_Class:
                compileClass(index, dst);
                break;
            case JsNodeKind_NewTarget:
                readPseudo(scope, nameNewTarget, dst, false);
                break;
            case JsNodeKind_SuperCall: {
                uint32_t function = temp();
                readPseudo(scope, nameFunctionObject, function, false);
                uint32_t newTarget = temp();
                readPseudo(scope, nameNewTarget, newTarget, false);
                uint32_t first = kJsNone;
                uint32_t count = arguments(scope, node, &first);
                uint32_t result = temp();
                emitOp(JsOp_SuperCall);
                emit(result);
                emit(function);
                emit(newTarget);
                emit(first);
                emit(count);
                // The this of the constructor, which must be unbound, is bound to the result, which takes the fields.
                Resolution resolution = {};
                resolve(scope, nameThis, &resolution, false);
                resolution.withs.reset();
                uint32_t current = temp();
                readPseudo(scope, nameThis, current, false);
                emit1(JsOp_InitThis, current);
                writeBinding(scope, resolution.binding, result, true);
                emit2(JsOp_InitFields, result, function);
                emit2(JsOp_Move, dst, result);
                break;
            }
            case JsNodeKind_Unary:
                unary(scope, node, dst);
                break;
            case JsNodeKind_Update:
                update(scope, node, dst);
                break;
            case JsNodeKind_Binary: {
                if (at(node.first).kind == JsNodeKind_PrivateName) {
                    uint32_t key = temp();
                    readName(scope, at(node.first).name, key, false);
                    uint32_t object = value(scope, node.second, temp());
                    emit3(JsOp_HasPrivate, dst, object, key);
                    break;
                }
                // A chain of binary operators nests on its left, as a + b + c is (a + b) + c, and is compiled by a loop
                // rather than a recursion, so that a chain of any length compiles: the innermost left operand first,
                // and then each right operand and its operator outward.
                RawArray<uint32_t> spine{};
                spine.push(index);
                for (uint32_t left = node.first; at(left).kind == JsNodeKind_Binary &&
                        at(at(left).first).kind != JsNodeKind_PrivateName; left = at(left).first)
                    spine.push(left);
                uint32_t sum = temp();
                uint32_t first = value(scope, at(spine.last()).first, sum);
                if (first != sum)
                    emit2(JsOp_Move, sum, first);
                for (uint32_t i = spine.count; i-- > 0 && !failed;) {
                    const JsNode& step = at(spine.data[i]);
                    uint32_t b = value(scope, step.second, temp());
                    setLine(spine.data[i]);
                    emit3(binaryOp(JsToken(step.op)), i == 0 ? dst : sum, sum, b);
                    f->nextRegister = sum + 1;
                }
                spine.reset();
                break;
            }
            case JsNodeKind_Logical: {
                // A chain of logical operators nests on its left too, and is compiled by a loop: the innermost left
                // operand, and then each right operand behind its short circuit, outward.
                RawArray<uint32_t> spine{};
                spine.push(index);
                for (uint32_t left = node.first; at(left).kind == JsNodeKind_Logical; left = at(left).first)
                    spine.push(left);
                uint32_t first = value(scope, at(spine.last()).first, dst);
                if (first != dst)
                    emit2(JsOp_Move, dst, first);
                for (uint32_t i = spine.count; i-- > 0 && !failed;) {
                    const JsNode& step = at(spine.data[i]);
                    uint32_t skip = shortCircuit(step.op, dst);
                    expression(scope, step.second, dst);
                    land(skip);
                }
                spine.reset();
                break;
            }
            case JsNodeKind_Conditional: {
                uint32_t otherwise = jumpOn(scope, node.first, false);
                f->nextRegister = mark;
                expression(scope, node.second, dst);
                uint32_t end = jump(JsOp_Jump);
                land(otherwise);
                expression(scope, node.third, dst);
                land(end);
                break;
            }
            case JsNodeKind_Assign:
                assign(scope, node, dst);
                break;
            case JsNodeKind_Await: {
                uint32_t v = value(scope, node.first, temp());
                emit2(JsOp_Move, dst, emitAwait(v));
                break;
            }
            case JsNodeKind_Yield:
                if ((node.flags & JsNodeFlag_Delegate) != 0) {
                    yieldDelegate(scope, node, dst);
                } else {
                    uint32_t v = temp();
                    if (node.first == kJsNone)
                        emit1(JsOp_LoadUndefined, v);
                    else
                        v = value(scope, node.first, v);
                    // An async generator yields what the value settles with (ecma262/#sec-yield).
                    bool async = asyncGenerator();
                    if (async)
                        v = emitAwait(v);
                    uint32_t received = temp();
                    temp();                     // the JsResume
                    emitOp(JsOp_Yield);
                    emit(received);
                    emit(v);
                    emit(async ? 1 : 0);
                    if (async)
                        unwrapReturn(received);
                    resumeDispatch(scope, received);
                    emit2(JsOp_Move, dst, received);
                }
                break;
            case JsNodeKind_Call:
                call(scope, node, dst);
                break;
            case JsNodeKind_ImportMeta:
                emit1(JsOp_ImportMeta, dst);
                break;
            case JsNodeKind_ImportCall: {
                uint32_t specifier = stable(scope, node.first, temp(), node.second);
                uint32_t options = node.second != kJsNone ? value(scope, node.second, temp()) : kJsNone;
                emit3(JsOp_ImportCall, dst, specifier, options);
                break;
            }
            case JsNodeKind_New: {
                // The constructor's value comes before the arguments, which may assign a local that holds it.
                const JsNode& constructor = at(node.first);
                bool reassigned = false;
                for (uint32_t i = 0; i < node.listCount && constructor.kind == JsNodeKind_Identifier; ++i)
                    reassigned = reassigned || assignsName(item(node, i), constructor.name);
                uint32_t callee = temp();
                if (reassigned)
                    expression(scope, node.first, callee);
                else
                    callee = value(scope, node.first, callee);
                uint32_t first = kJsNone;
                uint32_t count = arguments(scope, node, &first);
                nameCallee(node.first);
                emitOp(JsOp_New);
                emit(dst);
                emit(callee);
                emit(first);
                emit(count);
                break;
            }
            case JsNodeKind_Member:
            case JsNodeKind_Index: {
                Target t = target(scope, index);
                readTarget(scope, t, dst);
                break;
            }
            case JsNodeKind_OptionalChain: {
                uint32_t links = chainLinks.count;
                expression(scope, node.first, dst);
                chainEnd(links, JsOp_LoadUndefined, dst);
                break;
            }
            case JsNodeKind_Sequence:
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    expression(scope, item(node, i), dst);
                    f->nextRegister = mark;
                }
                break;
            default:
                fail("unsupported expression", node.line);
                break;
        }
        f->nextRegister = mark;
    }

    // A link of the optional chain (ecma262/#sec-optional-chains) that is compiling: skips the rest of the chain when
    // `value`, its object or callee, is undefined or null (JsNodeFlag_Optional).
    void chainLink(const JsNode& node, uint32_t value) {
        if ((node.flags & JsNodeFlag_Optional) != 0)
            chainLinks.push(jump(JsOp_JumpIfNullish, value));
    }

    // Ends an optional chain whose links began at `links`: a link that skipped lands here, where `op` loads the chain's
    // value into `dst`, undefined for a read and true for a delete.
    void chainEnd(uint32_t links, JsOp op, uint32_t dst) {
        if (chainLinks.count == links)
            return;
        uint32_t end = jump(JsOp_Jump);
        for (uint32_t i = links; i < chainLinks.count; ++i)
            land(chainLinks.data[i]);
        chainLinks.count = links;
        emit1(op, dst);
        land(end);
    }

    // Jumps to the end of `??` when the value is neither undefined nor null. Emits the jump of a logical operator
    // (ecma262/#sec-binary-logical-operators), &&, || or ??, or its assignment, that skips its right side: the left
    // side in `value` is its result.
    uint32_t shortCircuit(uint32_t op, uint32_t value) {
        if (op == JsToken_AmpersandAmpersand || op == JsToken_AmpersandAmpersandAssign)
            return jump(JsOp_JumpIfFalse, value);
        if (op == JsToken_BarBar || op == JsToken_BarBarAssign)
            return jump(JsOp_JumpIfTrue, value);
        return notNullishJump(value);
    }

    uint32_t notNullishJump(uint32_t value) {
        uint32_t nullish = jump(JsOp_JumpIfNullish, value);
        uint32_t end = jump(JsOp_Jump);
        land(nullish);
        return end;
    }

    // The op of a binary operator, which EvaluateStringOrNumericBinaryExpression
    // (ecma262/#sec-evaluatestringornumericbinaryexpression) applies.
    JsOp binaryOp(JsToken token) {
        switch (token) {
            case JsToken_Plus:
            case JsToken_PlusAssign:
                return JsOp_Add;
            case JsToken_Minus:
            case JsToken_MinusAssign:
                return JsOp_Sub;
            case JsToken_Star:
            case JsToken_StarAssign:
                return JsOp_Mul;
            case JsToken_Slash:
            case JsToken_SlashAssign:
                return JsOp_Div;
            case JsToken_Percent:
            case JsToken_PercentAssign:
                return JsOp_Mod;
            case JsToken_StarStar:
            case JsToken_StarStarAssign:
                return JsOp_Exp;
            case JsToken_ShiftLeft:
            case JsToken_ShiftLeftAssign:
                return JsOp_Shl;
            case JsToken_ShiftRight:
            case JsToken_ShiftRightAssign:
                return JsOp_Shr;
            case JsToken_ShiftRightUnsigned:
            case JsToken_ShiftRightUnsignedAssign:
                return JsOp_Ushr;
            case JsToken_Ampersand:
            case JsToken_AmpersandAssign:
                return JsOp_BitAnd;
            case JsToken_Bar:
            case JsToken_BarAssign:
                return JsOp_BitOr;
            case JsToken_Caret:
            case JsToken_CaretAssign:
                return JsOp_BitXor;
            case JsToken_Equal:
                return JsOp_Eq;
            case JsToken_NotEqual:
                return JsOp_Ne;
            case JsToken_StrictEqual:
                return JsOp_StrictEq;
            case JsToken_StrictNotEqual:
                return JsOp_StrictNe;
            case JsToken_Less:
                return JsOp_Lt;
            case JsToken_LessEqual:
                return JsOp_Le;
            case JsToken_Greater:
                return JsOp_Gt;
            case JsToken_GreaterEqual:
                return JsOp_Ge;
            case JsToken_In:
                return JsOp_In;
            case JsToken_Instanceof:
                return JsOp_InstanceOf;
            default:
                return JsOp_Add;
        }
    }

    // The unary operators (ecma262/#sec-unary-operators).
    void unary(uint32_t scope, const JsNode& node, uint32_t dst) {
        JsToken op = JsToken(node.op);
        const JsNode& operand = at(node.first);
        if (op == JsToken_Typeof && operand.kind == JsNodeKind_Identifier) {
            uint32_t v = temp();
            readName(scope, operand.name, v, true);
            emit2(JsOp_Typeof, dst, v);
            return;
        }
        if (op == JsToken_Delete) {
            if ((operand.kind == JsNodeKind_Member || operand.kind == JsNodeKind_Index) &&
                    at(operand.first).kind == JsNodeKind_Super) {
                // A super reference cannot be deleted, which throws once this is read.
                Target t = target(scope, node.first);
                (void)t;
                emitOp(JsOp_ThrowSuperDelete);
            } else if (operand.kind == JsNodeKind_OptionalChain && (at(operand.first).kind == JsNodeKind_Member ||
                    at(operand.first).kind == JsNodeKind_Index)) {
                // delete a?.b deletes unless the chain skips, and is then true.
                uint32_t links = chainLinks.count;
                deleteProperty(scope, at(operand.first), dst);
                chainEnd(links, JsOp_LoadTrue, dst);
            } else if (operand.kind == JsNodeKind_Member || operand.kind == JsNodeKind_Index) {
                deleteProperty(scope, operand, dst);
            } else if (operand.kind == JsNodeKind_Identifier) {
                // A with's object or a function's eval vars that hold the name delete their property.
                Resolution resolution = {};
                resolve(scope, operand.name, &resolution, false);
                RawArray<uint32_t> ends{};
                for (uint32_t i = 0; i < resolution.withs.count; ++i) {
                    uint32_t object = temp();
                    readBinding(scope, resolution.withs.data[i].binding, object);
                    emit3(JsOp_HasProperty, dst, object, operand.name);
                    uint32_t skip = jump(JsOp_JumpIfFalse, dst);
                    emit3(JsOp_DeleteProp, dst, object, operand.name);
                    ends.push(jump(JsOp_Jump));
                    land(skip);
                    f->nextRegister = object;
                }
                bool global = resolution.binding == kJsNone;
                resolution.withs.reset();
                if (global)
                    emit2(JsOp_DeleteGlobal, dst, operand.name);
                else
                    emit1(JsOp_LoadFalse, dst);
                for (uint32_t i = 0; i < ends.count; ++i)
                    land(ends.data[i]);
                ends.reset();
            } else {
                expression(scope, node.first, temp());
                emit1(JsOp_LoadTrue, dst);
            }
            return;
        }
        uint32_t v = value(scope, node.first, temp());
        switch (op) {
            case JsToken_Minus:
                emit2(JsOp_Neg, dst, v);
                break;
            case JsToken_Plus:
                emit2(JsOp_ToNumber, dst, v);
                break;
            case JsToken_Bang:
                emit2(JsOp_Not, dst, v);
                break;
            case JsToken_Tilde:
                emit2(JsOp_BitNot, dst, v);
                break;
            case JsToken_Typeof:
                emit2(JsOp_Typeof, dst, v);
                break;
            case JsToken_Void:
                emit1(JsOp_LoadUndefined, dst);
                break;
            default:
                fail("unsupported operator", node.line);
                break;
        }
    }

    // The delete operator (ecma262/#sec-delete-operator): deletes a property that a Member or an Index names, which may
    // be a link of an optional chain.
    void deleteProperty(uint32_t scope, const JsNode& operand, uint32_t dst) {
        uint32_t later = operand.kind == JsNodeKind_Index ? operand.second : kJsNone;
        uint32_t object = stable(scope, operand.first, temp(), later);
        chainLink(operand, object);
        if (operand.kind == JsNodeKind_Member) {
            emit3(JsOp_DeleteProp, dst, object, operand.name);
        } else {
            uint32_t key = value(scope, operand.second, temp());
            emit3(JsOp_DeleteElem, dst, object, key);
        }
    }

    // A target of an assignment: the object and key registers of a property, or a name. What an assignment or a read
    // reaches: a name, a property of an object, or a property of super, which reads from the home object's prototype
    // with this as the receiver.
    struct Target {
        const JsNode* node;
        uint32_t object;
        uint32_t key;                   // a property's key, or a private member's private name
        bool super;
        uint32_t base;                  // a super reference's base (JsOp_SuperBase)
        uint32_t receiver;
        bool isPrivate;
        bool call;                      // a sloppy call, which throws once it is called, and is neither read nor
                                        // written
        uint32_t withObject;            // a name's register of the object that holds it, or undefined for its binding,
                                        // where an object may (resolveWithObject), or kJsNone
    };

    // Checks that a resolved object still holds the name, as an object environment record's GetBindingValue and
    // SetMutableBinding (ecma262/#sec-object-environment-records) do with HasProperty: strict code throws a
    // ReferenceError for a name that went, and sloppy code reads undefined. Returns the jump that a sloppy read takes
    // past the object's read, or kJsNone.
    uint32_t checkStillHeld(uint32_t name, uint32_t object, bool read, uint32_t dst) {
        uint32_t key = temp();
        emit2(JsOp_Load, key, nameConstant(name));
        uint32_t has = temp();
        emit3(JsOp_In, has, key, object);
        uint32_t held = jump(JsOp_JumpIfTrue, has);
        uint32_t skip = kJsNone;
        if (f->strict) {
            throwNotDefined(name);
        } else if (read) {
            emit1(JsOp_LoadUndefined, dst);
            skip = jump(JsOp_Jump);
        }
        land(held);
        f->nextRegister = key;
        return skip;
    }

    // GetValue of a name that resolveWithObject resolved: the object's property, or the binding's value.
    void readResolvedName(uint32_t scope, const Target& t, uint32_t dst) {
        uint32_t viaBinding = jump(JsOp_JumpIfNullish, t.withObject);
        uint32_t skip = checkStillHeld(t.node->name, t.withObject, true, dst);
        emitGetProp(dst, t.withObject, t.node->name);
        uint32_t end = jump(JsOp_Jump);
        land(viaBinding);
        uint32_t binding = bindingPastObjects(scope, t.node->name);
        if (binding != kJsNone)
            readBinding(scope, binding, dst, nodeIndex(t.node));
        else
            emitGetGlobal(JsOp_GetGlobal, dst, t.node->name);
        land(end);
        if (skip != kJsNone)
            land(skip);
    }

    // PutValue of a name: through the object that resolveWithObject resolved, or as writeName writes it.
    void writeResolvedOrName(uint32_t scope, const Target& t, uint32_t src) {
        if (t.withObject == kJsNone) {
            writeName(scope, t.node->name, src, t.node->line, nodeIndex(t.node));
            return;
        }
        uint32_t viaBinding = jump(JsOp_JumpIfNullish, t.withObject);
        checkStillHeld(t.node->name, t.withObject, false, kJsNone);
        emitStore(JsOp_SetProp, t.withObject, t.node->name, src);
        uint32_t end = jump(JsOp_Jump);
        land(viaBinding);
        uint32_t binding = bindingPastObjects(scope, t.node->name);
        if (binding != kJsNone) {
            writeBinding(scope, binding, src, false, nodeIndex(t.node));
        } else {
            emitOp(JsOp_SetGlobal);
            emit(t.node->name);
            emit(src);
            emit(f->strict ? JsGlobalSet_Strict : JsGlobalSet_Sloppy);
        }
        land(end);
    }

    // Evaluates the reference of the target `index`: a property's object and key. `later` is what the steps evaluate
    // after the reference and before they read or write it, as an assignment's value, or kJsNone.
    Target target(uint32_t scope, uint32_t index, uint32_t later = kJsNone) {
        const JsNode& node = at(index);
        Target t = {
            &node, kJsNone, kJsNone, false, kJsNone, kJsNone, (node.flags & JsNodeFlag_Private) != 0, false,
            kJsNone,
        };
        if (node.kind == JsNodeKind_Identifier) {
            t.withObject = resolveWithObject(scope, node.name);
            return t;
        }
        // A call that sloppy code assigns to is called, and then throws a ReferenceError before anything reads or
        // writes it (ecma262/#sec-static-semantics-assignmenttargettype, web-compat).
        if (node.kind == JsNodeKind_Call) {
            t.call = true;
            uint32_t v = temp();
            value(scope, index, v);
            emit2(JsOp_ThrowError, constant(jsCellValue(jsStringFromText(heap, "a call is not an assignment target"))),
                PrJsErrorKind_ReferenceError);
            f->nextRegister = v;
            return t;
        }
        bool isProperty = node.kind == JsNodeKind_Member || node.kind == JsNodeKind_Index;
        if (isProperty && at(node.first).kind == JsNodeKind_Super) {
            // A super reference (ecma262/#sec-super-keyword-runtime-semantics-evaluation): this, then the key's value,
            // then the base, and the key converts only as GetValue or PutValue takes the reference.
            t.super = true;
            t.receiver = temp();
            readPseudo(scope, nameThis, t.receiver, true);
            t.key = temp();
            if (node.kind == JsNodeKind_Member)
                emit2(JsOp_Load, t.key, nameConstant(node.name));
            else
                expression(scope, node.second, t.key);
            f->nextRegister = t.key + 1;
            uint32_t function = temp();
            readPseudo(scope, nameFunctionObject, function, false);
            t.base = function;
            emit2(JsOp_SuperBase, t.base, function);
        } else if (node.kind == JsNodeKind_Member) {
            t.object = stable(scope, node.first, temp(), later);
            chainLink(node, t.object);
            if (t.isPrivate) {
                t.key = temp();
                readName(scope, node.name, t.key, false);
            }
        } else if (node.kind == JsNodeKind_Index) {
            t.object = stable(scope, node.first, temp(), node.second, later);
            chainLink(node, t.object);
            t.key = stable(scope, node.second, temp(), later);
        }
        return t;
    }

    void readTarget(uint32_t scope, const Target& t, uint32_t dst) {
        if (t.call)
            return;
        if (t.super) {
            emitOp(JsOp_SuperGet);
            emit(dst);
            emit(t.base);
            emit(t.key);
            emit(t.receiver);
        } else if (t.isPrivate)
            emit3(JsOp_GetPrivate, dst, t.object, t.key);
        else if (t.node->kind == JsNodeKind_Member)
            emitGetProp(dst, t.object, t.node->name);
        else if (t.node->kind == JsNodeKind_Index)
            emit3(JsOp_GetElem, dst, t.object, t.key);
        else if (t.withObject != kJsNone)
            readResolvedName(scope, t, dst);
        else
            readName(scope, t.node->name, dst, false, nodeIndex(t.node));
    }

    // Reads a target that a write then takes the new value of, as a compound assignment and an update do. GetValue
    // (ecma262/#sec-getvalue) of an element or a super reference takes the base as an object, then the key as a
    // property key, which the reference keeps for the write: the key converts once, into a register of its own, as a
    // local's may hold it.
    void readTargetToWrite(uint32_t scope, Target& t, uint32_t dst) {
        bool element = t.node->kind == JsNodeKind_Index && !t.call;
        const JsNode* key = element ? &at(t.node->second) : nullptr;
        if (key != nullptr && key->kind != JsNodeKind_Number && key->kind != JsNodeKind_String) {
            emit1(JsOp_RequireObjectCoercible, t.super ? t.base : t.object);
            uint32_t converted = temp();
            emit2(JsOp_ToKey, converted, t.key);
            t.key = converted;
        }
        readTarget(scope, t, dst);
    }

    void writeTarget(uint32_t scope, const Target& t, uint32_t src) {
        if (t.call)
            return;
        if (t.super) {
            emitOp(JsOp_SuperSet);
            emit(t.base);
            emit(t.key);
            emit(src);
            emit(t.receiver);
        } else if (t.isPrivate)
            emit3(JsOp_SetPrivate, t.object, t.key, src);
        else if (t.node->kind == JsNodeKind_Member)
            emitStore(JsOp_SetProp, t.object, t.node->name, src);
        else if (t.node->kind == JsNodeKind_Index)
            emit3(JsOp_SetElem, t.object, t.key, src);
        else
            writeResolvedOrName(scope, t, src);
    }

    // Compiles an increment or a decrement, postfix (ecma262/#sec-postfix-increment-operator) or prefix
    // (ecma262/#sec-prefix-increment-operator), into `dst`, or for its effect alone if `dst` is kJsNone. A local's
    // register takes the new value in place.
    void update(uint32_t scope, const JsNode& node, uint32_t dst) {
        JsOp step = node.op == JsToken_PlusPlus ? JsOp_Inc : JsOp_Dec;
        uint32_t local = plainLocal(scope, node.first);
        if (local != kJsNone && (dst == kJsNone || (node.flags & JsNodeFlag_Prefix) != 0)) {
            emit2(step, local, local);
            if (dst != kJsNone)
                emit2(JsOp_Move, dst, local);
            return;
        }
        Target t = target(scope, node.first);
        uint32_t old = temp();
        readTargetToWrite(scope, t, old);
        emit2(JsOp_ToNumeric, old, old);
        uint32_t updated = temp();
        emit2(node.op == JsToken_PlusPlus ? JsOp_Inc : JsOp_Dec, updated, old);
        writeTarget(scope, t, updated);
        if (dst != kJsNone)
            emit2(JsOp_Move, dst, (node.flags & JsNodeFlag_Prefix) != 0 ? updated : old);
    }

    // Returns true if a function's node is a class field's initializer: a concise method, whose one parameter is the
    // field's key (jsInitializeFields).
    static bool isFieldInitializer(const JsNode& node) {
        constexpr JsNodeFlags kField = JsNodeFlag_Method | JsNodeFlag_Concise;
        return (node.flags & kField) == kField;
    }

    // Names an anonymous function or class by the name it is assigned to, as NamedEvaluation
    // (ecma262/#sec-runtime-semantics-namedevaluation) does.
    void nameFunction(uint32_t valueNode, uint32_t name) {
        if (valueNode == kJsNone || at(valueNode).name != kJsNone)
            return;
        if (at(valueNode).kind != JsNodeKind_Function && at(valueNode).kind != JsNodeKind_Class)
            return;
        *inferredNames.findOrInsert(uintptr_t(valueNode) + 1, name) = name;
    }

    // The name that a function's or a class's node takes from what it is assigned to (nameFunction), or kJsNone.
    uint32_t inferredName(uint32_t node) const {
        uint32_t found = inferredNames.find(uintptr_t(node) + 1);
        return found != kArrayMissing ? inferredNames.values.data[found] : kJsNone;
    }

    JsHashTable inferredNames;       // a node plus one to its inferred name

    // Names an anonymous function or class definition for the property key in register `key` as it is made, a getter's
    // and a setter's with their prefixes: NamedEvaluation (ecma262/#sec-runtime-semantics-namedevaluation) by a key
    // that only evaluation knows, and SetFunctionName in DefineMethodProperty (ecma262/#sec-definemethodproperty).
    void nameFunctionByKey(uint32_t valueNode, uint32_t key, JsPropertyKind kind) {
        if (valueNode == kJsNone || at(valueNode).name != kJsNone)
            return;
        if (at(valueNode).kind != JsNodeKind_Function && at(valueNode).kind != JsNodeKind_Class)
            return;
        keyNames.push({valueNode, key, kind});
    }

    struct KeyName {
        uint32_t node;
        uint32_t key;
        JsPropertyKind kind;
    };
    RawArray<KeyName> keyNames;

    // Emits the naming of a function or class that nameFunctionByKey asked for, if it did.
    void emitKeyName(uint32_t index, uint32_t function) {
        for (uint32_t i = 0; i < keyNames.count; ++i) {
            if (keyNames.data[i].node != index)
                continue;
            emitOp(JsOp_SetFunctionName);
            emit(function);
            emit(keyNames.data[i].key);
            emit(keyNames.data[i].kind);
            return;
        }
    }

    // Compiles an expression for its effects alone, as a statement or a for loop's update does: an assignment or an
    // update leaves no value.
    void effect(uint32_t scope, uint32_t index) {
        uint32_t mark = f->nextRegister;
        const JsNode& node = at(index);
        if (node.kind == JsNodeKind_Assign)
            assign(scope, node, kJsNone);
        else if (node.kind == JsNodeKind_Update)
            update(scope, node, kJsNone);
        else
            expression(scope, index, temp());
        f->nextRegister = mark;
    }

    // The register of a local that an assignment at the Identifier `index` writes as a register, without a check, or
    // kJsNone for any other target.
    uint32_t plainLocal(uint32_t scope, uint32_t index) {
        const JsNode& node = at(index);
        if (node.kind != JsNodeKind_Identifier)
            return kJsNone;
        Resolution resolution = {};
        resolve(scope, node.name, &resolution, false);
        bool local = resolution.withs.count == 0 && resolution.binding != kJsNone;
        resolution.withs.reset();
        if (!local)
            return kJsNone;
        const Binding& b = bindings.data[resolution.binding];
        bool writable = b.kind == BindingKind_Var || b.kind == BindingKind_Parameter || b.kind == BindingKind_Catch ||
            (b.kind == BindingKind_Let && initializedAt(b, index));
        return writable && !b.captured ? b.location : kJsNone;
    }

    // Returns true if the subtree of `index` may assign or update a name `name`: an assignment or an update whose
    // target names it, a destructuring pattern's targets included. A name that the target only reads, as an object's or
    // a computed key's, counts too, which costs a copy at most. It walks the subtree with a stack of its own, as a
    // chain of binary operators nests deeper than the native stack holds.
    bool assignsName(uint32_t index, uint32_t name) const {
        RawArray<uint32_t> pending{};
        pending.push(index);
        bool found = false;
        while (pending.count != 0 && !found) {
            uint32_t next = pending.last();
            pending.pop();
            if (next == kJsNone)
                continue;
            const JsNode& node = at(next);
            if ((node.kind == JsNodeKind_Assign || node.kind == JsNodeKind_Update) && node.first != kJsNone &&
                    mentionsName(node.first, name)) {
                found = true;
                continue;
            }
            const uint32_t children[] = {node.first, node.second, node.third, node.fourth};
            for (uint32_t child : children)
                pending.push(child);
            for (uint32_t i = 0; i < node.listCount; ++i)
                pending.push(item(node, i));
        }
        pending.reset();
        return found;
    }

    // Returns true if an identifier of the subtree of `index` is the name `name`.
    bool mentionsName(uint32_t index, uint32_t name) const {
        RawArray<uint32_t> pending{};
        pending.push(index);
        bool found = false;
        while (pending.count != 0 && !found) {
            uint32_t next = pending.last();
            pending.pop();
            if (next == kJsNone)
                continue;
            const JsNode& node = at(next);
            found = node.kind == JsNodeKind_Identifier && node.name == name;
            const uint32_t children[] = {node.first, node.second, node.third, node.fourth};
            for (uint32_t child : children)
                pending.push(child);
            for (uint32_t i = 0; i < node.listCount; ++i)
                pending.push(item(node, i));
        }
        pending.reset();
        return found;
    }

    // Compiles an operand that the subtrees `later` and `also` evaluate after, before its value is used, and returns
    // the register that holds its value: a local's own register, unless one of them may assign the local, which would
    // change the operand's value, and otherwise `dst` (ecma262/#sec-evaluation-order).
    uint32_t stable(uint32_t scope, uint32_t index, uint32_t dst, uint32_t later, uint32_t also = kJsNone) {
        uint32_t v = value(scope, index, dst);
        if (v == dst)
            return dst;
        uint32_t name = at(index).name;
        if ((later != kJsNone && assignsName(later, name)) || (also != kJsNone && assignsName(also, name))) {
            emit2(JsOp_Move, dst, v);
            return dst;
        }
        return v;
    }

    // Compiles an assignment (ecma262/#sec-assignment-operators-runtime-semantics-evaluation) into `dst`, or for its
    // effect alone if `dst` is kJsNone. An assignment to a local writes its register in place where the value's last
    // instruction is the only one that writes it, and writes it only once it succeeds: a call's result, and a compound
    // assignment's operator.
    void assign(uint32_t scope, const JsNode& node, uint32_t dst) {
        JsToken op = JsToken(node.op);
        if (jsIsPattern(tree, node.first)) {
            // The value is the assignment's, which the pattern's targets cannot change.
            uint32_t v = temp();
            expression(scope, node.second, v);
            bindTarget(scope, node.first, v, PatternMode_Assign);
            if (dst != kJsNone)
                emit2(JsOp_Move, dst, v);
            return;
        }
        uint32_t local = plainLocal(scope, node.first);
        if (local != kJsNone && op == JsToken_Assign && at(node.second).kind == JsNodeKind_Call) {
            expression(scope, node.second, local);
            if (dst != kJsNone)
                emit2(JsOp_Move, dst, local);
            return;
        }
        bool compound = op != JsToken_Assign && op != JsToken_AmpersandAmpersandAssign &&
            op != JsToken_BarBarAssign && op != JsToken_QuestionQuestionAssign;
        if (local != kJsNone && compound && !assignsName(node.second, at(node.first).name)) {
            uint32_t right = value(scope, node.second, temp());
            emit3(binaryOp(op), local, local, right);
            if (dst != kJsNone)
                emit2(JsOp_Move, dst, local);
            return;
        }
        Target t = target(scope, node.first, node.second);
        // An identifier that no parentheses cover names an anonymous function that it takes, as NamedEvaluation
        // (ecma262/#sec-runtime-semantics-namedevaluation) does in an assignment and a logical assignment.
        bool namesValue = t.node->kind == JsNodeKind_Identifier && (t.node->flags & JsNodeFlag_Parenthesized) == 0;
        if (namesValue && (op == JsToken_Assign || !compound))
            nameFunction(node.second, t.node->name);
        if (op == JsToken_Assign) {
            // A strict assignment to a name that the global environment does not have when the name resolves throws
            // once its value is evaluated (ecma262/#sec-putvalue), even if the value made the name.
            uint32_t resolved = kJsNone;
            if (f->strict && t.node->kind == JsNodeKind_Identifier && t.withObject == kJsNone &&
                    resolvesToGlobal(scope, t.node->name)) {
                resolved = temp();
                emit2(JsOp_HasGlobal, resolved, t.node->name);
            }
            uint32_t v = value(scope, node.second, temp());
            if (resolved != kJsNone) {
                uint32_t found = jump(JsOp_JumpIfTrue, resolved);
                throwNotDefined(t.node->name);
                land(found);
            }
            writeTarget(scope, t, v);
            if (dst != kJsNone)
                emit2(JsOp_Move, dst, v);
            return;
        }
        uint32_t current = temp();
        readTargetToWrite(scope, t, current);
        if (!compound) {
            if (dst != kJsNone)
                emit2(JsOp_Move, dst, current);
            uint32_t skip = shortCircuit(op, current);
            uint32_t v = value(scope, node.second, temp());
            writeTarget(scope, t, v);
            if (dst != kJsNone)
                emit2(JsOp_Move, dst, v);
            land(skip);
            return;
        }
        uint32_t right = value(scope, node.second, temp());
        emit3(binaryOp(op), current, current, right);
        writeTarget(scope, t, current);
        if (dst != kJsNone)
            emit2(JsOp_Move, dst, current);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Patterns

    // How a pattern's targets take their values: an assignment's, a var's, or bindings that a lexical declaration, a
    // parameter or a catch initializes.
    enum {
        PatternMode_Assign,
        PatternMode_Var,
        PatternMode_Initialize,
    };
    typedef uint8_t PatternMode;

    // A target that is no pattern, whose reference an assignment evaluates before the value that it takes.
    struct PatternTarget {
        uint32_t node;
        bool prepared;
        Target target;
    };

    PatternTarget prepareTarget(uint32_t scope, uint32_t index, PatternMode mode, uint32_t later = kJsNone) {
        PatternTarget t = {.node = index, .prepared = false, .target = {}};
        const JsNode& node = at(index);
        bool property = node.kind == JsNodeKind_Member || node.kind == JsNodeKind_Index;
        // A name resolves before the value is read too (ecma262/#sec-runtime-semantics-keyedbindinginitialization),
        // which a with's object that may hold it observes.
        bool withName = node.kind == JsNodeKind_Identifier && mode != PatternMode_Initialize &&
            resolvesThroughWith(scope, node.name);
        if ((mode == PatternMode_Assign && property) || withName) {
            t.prepared = true;
            t.target = target(scope, index, later);
        }
        return t;
    }

    void writePattern(uint32_t scope, const PatternTarget& t, uint32_t src, PatternMode mode) {
        if (t.prepared)
            writeTarget(scope, t.target, src);
        else
            bindTarget(scope, t.node, src, mode);
    }

    // Writes `src` to a target, as BindingInitialization (ecma262/#sec-runtime-semantics-bindinginitialization) does: a
    // name, a property, or a pattern, which takes its parts from the value.
    void bindTarget(uint32_t scope, uint32_t index, uint32_t src, PatternMode mode) {
        const JsNode& node = at(index);
        if (node.kind == JsNodeKind_ArrayPattern) {
            arrayPattern(scope, index, src, mode);
        } else if (node.kind == JsNodeKind_ObjectPattern) {
            objectPattern(scope, index, src, mode);
        } else if (node.kind == JsNodeKind_Identifier && mode != PatternMode_Assign) {
            declareValue(scope, node.name, src, mode == PatternMode_Initialize, node.line);
        } else {
            uint32_t mark = f->nextRegister;
            Target t = target(scope, index);
            writeTarget(scope, t, src);
            f->nextRegister = mark;
        }
    }

    // Replaces an undefined value in `v`, a register of the pattern's own, with a Default's value.
    void applyDefault(uint32_t scope, uint32_t element, uint32_t v) {
        const JsNode& node = at(element);
        uint32_t mark = f->nextRegister;
        uint32_t undefinedValue = temp();
        emit1(JsOp_LoadUndefined, undefinedValue);
        uint32_t isUndefined = temp();
        emit3(JsOp_StrictEq, isUndefined, v, undefinedValue);
        uint32_t skip = jump(JsOp_JumpIfFalse, isUndefined);
        if (at(node.first).kind == JsNodeKind_Identifier)
            nameFunction(node.second, at(node.first).name);
        f->nextRegister = mark;
        expression(scope, node.second, v);
        land(skip);
    }

    // Steps the iterator of an array pattern into `v`, or leaves it undefined once the iterator is done. `done` is true
    // while a step runs, so that an exception of the iterator's own next does not close it.
    void stepPattern(uint32_t iterator, uint32_t done, uint32_t v) {
        emit1(JsOp_LoadUndefined, v);
        uint32_t skip = jump(JsOp_JumpIfTrue, done);
        emit1(JsOp_LoadTrue, done);
        emit3(JsOp_IteratorStep, v, iterator, 0);
        uint32_t exhausted = lastOperand();
        emit1(JsOp_LoadFalse, done);
        patch(exhausted, here());
        land(skip);
    }

    // IteratorBindingInitialization (ecma262/#sec-runtime-semantics-iteratorbindinginitialization) and
    // IteratorDestructuringAssignmentEvaluation
    // (ecma262/#sec-runtime-semantics-iteratordestructuringassignmentevaluation): each element takes the iterator's
    // next value, and the iterator closes unless it is done. An exception of an element's target or default closes it
    // too, by a handler that throws the exception again, and so does a generator's return at a yield in the pattern.
    void arrayPattern(uint32_t scope, uint32_t index, uint32_t src, PatternMode mode) {
        const JsNode& node = at(index);
        uint32_t mark = f->nextRegister;
        uint32_t iterator = temp();
        temp();                                 // the iterator's next
        emit2(JsOp_GetIterator, iterator, src);
        uint32_t done = temp();
        emit1(JsOp_LoadFalse, done);
        uint32_t savedEnv = temp();
        emit1(JsOp_SaveEnv, savedEnv);
        uint32_t tryIndex = f->tries.count;
        f->tries.push({here(), {}});
        finallyScopes.resize(f->tries.count);
        Context closing = {
            .kind = ContextKind_Iterator,
            .finallyNode = kJsNone,
            .tryIndex = tryIndex,
            .iterator = iterator,
            .done = done,
        };
        f->contexts.push(closing);
        for (uint32_t i = 0; i < node.listCount; ++i) {
            uint32_t elementMark = f->nextRegister;
            uint32_t element = item(node, i);
            if (element == kJsNone) {
                stepPattern(iterator, done, temp());
            } else if (at(element).kind == JsNodeKind_Rest) {
                PatternTarget t = prepareTarget(scope, at(element).first, mode);
                uint32_t array = temp();
                emit1(JsOp_NewArray, array);
                uint32_t v = temp();
                uint32_t top = here();
                uint32_t finished = jump(JsOp_JumpIfTrue, done);
                emit1(JsOp_LoadTrue, done);
                emit3(JsOp_IteratorStep, v, iterator, 0);
                uint32_t exhausted = lastOperand();
                emit1(JsOp_LoadFalse, done);
                emit2(JsOp_ArrayPush, array, v);
                emitOp(JsOp_Safepoint);
                emit1(JsOp_Jump, top);
                patch(exhausted, here());
                land(finished);
                writePattern(scope, t, array, mode);
            } else {
                bool defaulted = at(element).kind == JsNodeKind_Default;
                PatternTarget t =
                    prepareTarget(scope, defaulted ? at(element).first : element, mode, defaulted ? at(element).second : kJsNone);
                uint32_t v = temp();
                stepPattern(iterator, done, v);
                if (defaulted)
                    applyDefault(scope, element, v);
                writePattern(scope, t, v, mode);
            }
            f->nextRegister = elementMark;
        }
        closeSegment(tryIndex);
        f->contexts.pop();
        uint32_t skipClose = jump(JsOp_JumpIfTrue, done);
        emit1(JsOp_IteratorClose, iterator);
        land(skipClose);
        uint32_t after = jump(JsOp_Jump);
        uint32_t handlerStart = here();
        uint32_t exception = temp();
        emit1(JsOp_RestoreEnv, savedEnv);
        uint32_t skipQuiet = jump(JsOp_JumpIfTrue, done);
        emit1(JsOp_IteratorCloseQuiet, iterator);
        land(skipQuiet);
        emit1(JsOp_Throw, exception);
        TryRecord& record = f->tries.data[tryIndex];
        for (uint32_t i = 0; i < record.segments.count; ++i) {
            const JsHandler& segment = record.segments.data[i];
            f->code->handlers.push({segment.start, segment.end, handlerStart, exception});
        }
        record.segments.reset();
        land(after);
        f->nextRegister = mark;
    }

    // ObjectBindingPattern (ecma262/#prod-ObjectBindingPattern) and ObjectAssignmentPattern
    // (ecma262/#prod-ObjectAssignmentPattern): each property's value, by its key, and a rest of the properties that the
    // others leave.
    void objectPattern(uint32_t scope, uint32_t index, uint32_t src, PatternMode mode) {
        const JsNode& node = at(index);
        uint32_t mark = f->nextRegister;
        // The value stays in a register of its own, which a target of the pattern cannot change.
        uint32_t object = temp();
        emit2(JsOp_Move, object, src);
        emit1(JsOp_RequireObjectCoercible, object);
        bool rest = node.listCount != 0 && at(item(node, node.listCount - 1)).kind == JsNodeKind_Rest;
        uint32_t excluded = kJsNone;
        if (rest) {
            excluded = temp();
            emit1(JsOp_NewArray, excluded);
        }
        for (uint32_t i = 0; i < node.listCount; ++i) {
            uint32_t propertyMark = f->nextRegister;
            const JsNode& property = at(item(node, i));
            if (property.kind == JsNodeKind_Rest) {
                PatternTarget t = prepareTarget(scope, property.first, mode);
                uint32_t v = temp();
                emit1(JsOp_NewObject, v);
                emit3(JsOp_CopyDataProperties, v, object, excluded);
                writePattern(scope, t, v, mode);
                f->nextRegister = propertyMark;
                continue;
            }
            uint32_t key = temp();
            const JsNode& keyNode = at(property.first);
            bool named = (property.flags & JsNodeFlag_Computed) == 0 && keyNode.kind == JsNodeKind_Identifier;
            if ((property.flags & JsNodeFlag_Computed) != 0) {
                uint32_t v = value(scope, property.first, key);
                emit2(JsOp_ToKey, key, v);
            } else {
                loadKey(keyNode, key);
            }
            if (rest)
                emit2(JsOp_ArrayPush, excluded, key);
            bool defaulted = at(property.second).kind == JsNodeKind_Default;
            PatternTarget t = prepareTarget(scope, defaulted ? at(property.second).first : property.second, mode,
                defaulted ? at(property.second).second : kJsNone);
            uint32_t v = temp();
            if (named)
                emitGetProp(v, object, keyNode.name);
            else
                emit3(JsOp_GetElem, v, object, key);
            if (defaulted)
                applyDefault(scope, property.second, v);
            writePattern(scope, t, v, mode);
            f->nextRegister = propertyMark;
        }
        f->nextRegister = mark;
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Generators

    // Jumps to the returned operand when the register holds the resume mode.
    uint32_t jumpIfResume(uint32_t mode, JsResume resume) {
        uint32_t k = temp();
        emit2(JsOp_Load, k, constant(jsNumber(resume)));
        uint32_t same = temp();
        emit3(JsOp_StrictEq, same, mode, k);
        f->nextRegister = k;
        return jump(JsOp_JumpIfTrue, same);
    }

    // A return from where the generator resumes: it leaves its contexts as a return statement does.
    void generatorReturn(uint32_t scope, uint32_t v) {
        unwind(0, scope);
        emitReturn(scope, v);
        reopen(0);
    }

    // What a yield does once it resumes, with what it received and the JsResume after: next goes on, throw throws it
    // there, and return returns it there.
    void resumeDispatch(uint32_t scope, uint32_t received) {
        uint32_t mode = received + 1;
        uint32_t throwing = jumpIfResume(mode, JsResume_Throw);
        uint32_t returning = jumpIfResume(mode, JsResume_Return);
        uint32_t next = jump(JsOp_Jump);
        land(throwing);
        emit1(JsOp_Throw, received);
        land(returning);
        generatorReturn(scope, received);
        land(next);
    }

    bool asyncGenerator() const {
        constexpr JsCodeFlags kAsyncGenerator = JsCodeFlag_Async | JsCodeFlag_Generator;
        return (f->code->flags & kAsyncGenerator) == kAsyncGenerator;
    }

    // Await (ecma262/#await) of the value in `v`: the frame suspends until the value settles, and goes on with what it
    // fulfills with, in the register that it returns, or throws what it rejects with.
    uint32_t emitAwait(uint32_t v) {
        uint32_t received = temp();
        temp();                                 // the JsResume
        emitOp(JsOp_Await);
        emit(received);
        emit(v);
        emit(0);
        uint32_t throwing = jumpIfResume(received + 1, JsResume_Throw);
        uint32_t next = jump(JsOp_Jump);
        land(throwing);
        emit1(JsOp_Throw, received);
        land(next);
        return received;
    }

    // AsyncGeneratorUnwrapYieldResumption (ecma262/#sec-asyncgeneratorunwrapyieldresumption): a return that an async
    // generator resumes with returns what its value settles with, or throws what it rejects with. Rewrites the received
    // value and its JsResume.
    void unwrapReturn(uint32_t received) {
        uint32_t mode = received + 1;
        uint32_t mark = f->nextRegister;
        uint32_t k = temp();
        emit2(JsOp_Load, k, constant(jsNumber(JsResume_Return)));
        uint32_t same = temp();
        emit3(JsOp_StrictEq, same, mode, k);
        uint32_t other = jump(JsOp_JumpIfFalse, same);
        uint32_t settled = temp();
        uint32_t settledMode = temp();
        emitOp(JsOp_Await);
        emit(settled);
        emit(received);
        emit(0);
        emit2(JsOp_Move, received, settled);
        uint32_t fulfilled = jumpIfResume(settledMode, JsResume_Next);
        emit2(JsOp_Move, mode, settledMode);
        land(fulfilled);
        land(other);
        f->nextRegister = mark;
    }

    // AsyncIteratorClose (ecma262/#sec-asynciteratorclose) of a normal completion: the iterator's return, whose result
    // the frame awaits, and whose errors throw. A quiet close is of a throw completion, whose errors are ignored, so
    // that the exception that leaves the loop stays the one that it throws.
    void asyncIteratorClose(uint32_t iterator, bool quiet) {
        uint32_t mark = f->nextRegister;
        uint32_t start = here();
        uint32_t method = temp();
        emitGetProp(method, iterator, jsNameFromText(heap, "return"));
        uint32_t none = jump(JsOp_JumpIfNullish, method);
        uint32_t result = temp();
        emitOp(JsOp_Call);
        emit(result);
        emit(method);
        emit(iterator);
        emit(f->nextRegister);
        emit(0);
        uint32_t callEnd = here();
        if (quiet) {
            uint32_t settled = temp();
            temp();                             // the JsResume, which a quiet close ignores
            emitOp(JsOp_Await);
            emit(settled);
            emit(result);
            emit(0);
            uint32_t end = jump(JsOp_Jump);
            // What the lookup or the call throws is ignored.
            uint32_t exception = temp();
            f->code->handlers.push({start, callEnd, here(), exception});
            land(end);
        } else {
            uint32_t settled = emitAwait(result);
            emit1(JsOp_RequireObject, settled);
        }
        land(none);
        f->nextRegister = mark;
    }

    // yield* (ecma262/#sec-generator-function-definitions-runtime-semantics-evaluation): each step of the iterable's
    // iterator, whose results the generator yields as they are, until it is done. throw and return go to the iterator's
    // own, and its value when it is done is the expression's, or the generator's return for return.
    void yieldDelegate(uint32_t scope, const JsNode& node, uint32_t dst) {
        if (asyncGenerator()) {
            yieldDelegateAsync(scope, node, dst);
            return;
        }
        uint32_t iterator = temp();
        temp();                                 // the iterator's next
        emit2(JsOp_GetIterator, iterator, value(scope, node.first, temp()));
        uint32_t received = temp();
        uint32_t mode = temp();
        emit1(JsOp_LoadUndefined, received);
        emit2(JsOp_Load, mode, constant(jsNumber(JsResume_Next)));
        uint32_t result = temp();
        uint32_t top = here();
        emitOp(JsOp_DelegateStep);
        emit(result);
        emit(iterator);
        emit(received);
        emit(0);
        uint32_t noReturn = lastOperand();
        uint32_t done = temp();
        emitGetProp(done, result, heap->nameDone);
        uint32_t pending = jump(JsOp_JumpIfFalse, done);
        uint32_t v = temp();
        emitGetProp(v, result, heap->nameValue);
        uint32_t returning = jumpIfResume(mode, JsResume_Return);
        emit2(JsOp_Move, dst, v);
        uint32_t end = jump(JsOp_Jump);
        land(returning);
        generatorReturn(scope, v);
        land(pending);
        emitOp(JsOp_Yield);
        emit(received);
        emit(result);
        emit(1);
        emitOp(JsOp_Safepoint);
        emit1(JsOp_Jump, top);
        // The iterator has no return of its own: the generator returns what it received.
        patch(noReturn, here());
        generatorReturn(scope, received);
        land(end);
    }

    // yield* of an async generator: the steps of an async iterator, or of a sync one's async iterator, whose results
    // the frame awaits, and whose values it yields without awaiting them again.
    void yieldDelegateAsync(uint32_t scope, const JsNode& node, uint32_t dst) {
        uint32_t iterator = temp();
        uint32_t nextMethod = temp();
        emit3(JsOp_GetIterator, iterator, value(scope, node.first, temp()), 1);
        uint32_t received = temp();
        uint32_t mode = temp();
        emit1(JsOp_LoadUndefined, received);
        emit2(JsOp_Load, mode, constant(jsNumber(JsResume_Next)));
        uint32_t top = here();
        uint32_t method = temp();
        uint32_t result = temp();
        // The method that the mode calls: next, or the iterator's throw or return.
        emit2(JsOp_Move, method, nextMethod);
        uint32_t next = jumpIfResume(mode, JsResume_Next);
        uint32_t throwing = jumpIfResume(mode, JsResume_Throw);
        emitGetProp(method, iterator, jsNameFromText(heap, "return"));
        uint32_t call = jump(JsOp_Jump);
        land(throwing);
        emitGetProp(method, iterator, jsNameFromText(heap, "throw"));
        uint32_t hasThrow = jump(JsOp_JumpIfNullish, method);
        uint32_t callThrow = jump(JsOp_Jump);
        // The iterator cannot take the exception: it closes, and the protocol's error is thrown.
        land(hasThrow);
        asyncIteratorClose(iterator, false);
        emit2(JsOp_ThrowError, constant(jsCellValue(jsStringFromText(heap, "yield*'s iterator has no throw method"))),
            PrJsErrorKind_TypeError);
        land(call);
        // The iterator has no return of its own: the generator returns what it received, once it settles.
        uint32_t hasReturn = jump(JsOp_JumpIfNullish, method);
        land(callThrow);
        land(next);
        emitOp(JsOp_Call);
        emit(result);
        emit(method);
        emit(iterator);
        emit(received);
        emit(1);
        uint32_t settled = emitAwait(result);
        emit1(JsOp_RequireObject, settled);
        uint32_t done = temp();
        emitGetProp(done, settled, heap->nameDone);
        uint32_t pending = jump(JsOp_JumpIfFalse, done);
        uint32_t v = temp();
        emitGetProp(v, settled, heap->nameValue);
        uint32_t returning = jumpIfResume(mode, JsResume_Return);
        emit2(JsOp_Move, dst, v);
        uint32_t end = jump(JsOp_Jump);
        land(returning);
        generatorReturn(scope, emitAwait(v));
        land(pending);
        uint32_t yielded = temp();
        emitGetProp(yielded, settled, heap->nameValue);
        emitOp(JsOp_Yield);
        emit(received);
        emit(yielded);
        emit(1);
        unwrapReturn(received);
        emitOp(JsOp_Safepoint);
        emit1(JsOp_Jump, top);
        land(hasReturn);
        generatorReturn(scope, emitAwait(received));
        land(end);
    }

    // Compiles a call's arguments into consecutive registers, writes the first of them to `first`, and returns their
    // count, or with a spread among them, makes them an array in the first register and returns kJsSpreadArguments. A
    // lone argument that is a local's register is that register, which a call reads from as it begins.
    uint32_t arguments(uint32_t scope, const JsNode& node, uint32_t* first) {
        *first = f->nextRegister;
        bool spread = false;
        for (uint32_t i = 0; i < node.listCount; ++i)
            spread = spread || at(item(node, i)).kind == JsNodeKind_Spread;
        if (spread) {
            uint32_t array = temp();
            emit1(JsOp_NewArray, array);
            for (uint32_t i = 0; i < node.listCount; ++i)
                pushElement(scope, array, item(node, i));
            return kJsSpreadArguments;
        }
        if (node.listCount == 1) {
            uint32_t r = temp();
            *first = value(scope, item(node, 0), r);
            f->nextRegister = r + 1;
            return 1;
        }
        for (uint32_t i = 0; i < node.listCount; ++i) {
            uint32_t r = temp();
            expression(scope, item(node, i), r);
            f->nextRegister = r + 1;
        }
        return node.listCount;
    }

    // Appends an element of an array literal or an argument to `array`: a value, or each value of a spread's iterable.
    void pushElement(uint32_t scope, uint32_t array, uint32_t element) {
        uint32_t mark = f->nextRegister;
        const JsNode& node = at(element);
        if (node.kind == JsNodeKind_Spread)
            emit2(JsOp_ArraySpread, array, value(scope, node.first, temp()));
        else
            emit2(JsOp_ArrayPush, array, value(scope, element, temp()));
        f->nextRegister = mark;
    }

    // Reads the function that a Member or an Index names into `function`, and its object into `receiver`, which the
    // call receives.
    void propertyCallee(uint32_t scope, const JsNode& callee, uint32_t function, uint32_t receiver) {
        uint32_t object = value(scope, callee.first, receiver);
        if (object != receiver)
            emit2(JsOp_Move, receiver, object);
        chainLink(callee, receiver);
        if (callee.kind == JsNodeKind_Index) {
            uint32_t key = value(scope, callee.second, temp());
            emit3(JsOp_GetElem, function, receiver, key);
        } else if ((callee.flags & JsNodeFlag_Private) != 0) {
            uint32_t key = temp();
            readName(scope, callee.name, key, false);
            emit3(JsOp_GetPrivate, function, receiver, key);
        } else {
            emitGetProp(function, receiver, callee.name);
        }
        f->nextRegister = receiver + 1;
    }

    // A call (ecma262/#sec-function-calls-runtime-semantics-evaluation), through EvaluateCall
    // (ecma262/#sec-evaluatecall).
    void call(uint32_t scope, const JsNode& node, uint32_t dst) {
        const JsNode& callee = at(node.first);
        uint32_t function = temp();
        uint32_t receiver = temp();
        bool undefinedReceiver = false;     // the call's receiver is undefined, which its operand says without a load
        bool superCallee = (callee.kind == JsNodeKind_Member || callee.kind == JsNodeKind_Index) &&
            at(callee.first).kind == JsNodeKind_Super;
        if (superCallee) {
            // super.m(...) calls the home object's prototype's method with this.
            Target t = target(scope, node.first);
            readTarget(scope, t, function);
            emit2(JsOp_Move, receiver, t.receiver);
            f->nextRegister = receiver + 1;
        } else if (callee.kind == JsNodeKind_Member || callee.kind == JsNodeKind_Index) {
            propertyCallee(scope, callee, function, receiver);
        } else if (callee.kind == JsNodeKind_OptionalChain && (at(callee.first).kind == JsNodeKind_Member ||
                at(callee.first).kind == JsNodeKind_Index)) {
            // (a?.b)() calls with a as this, as a.b() does, and calls undefined if the chain skips.
            uint32_t links = chainLinks.count;
            propertyCallee(scope, at(callee.first), function, receiver);
            chainEnd(links, JsOp_LoadUndefined, function);
        } else if (callee.kind == JsNodeKind_Identifier) {
            // A call of a name that a with's object holds receives the object, and of any other undefined.
            Resolution resolution = {};
            resolve(scope, callee.name, &resolution, false);
            if (resolution.withs.count != 0)
                emit1(JsOp_LoadUndefined, receiver);
            else
                undefinedReceiver = true;
            RawArray<uint32_t> ends{};
            for (uint32_t i = 0; i < resolution.withs.count; ++i) {
                uint32_t object = temp();
                readBinding(scope, resolution.withs.data[i].binding, object);
                uint32_t has = temp();
                emit3(JsOp_HasProperty, has, object, callee.name);
                uint32_t skip = jump(JsOp_JumpIfFalse, has);
                uint32_t gone = checkStillHeld(callee.name, object, true, function);
                emitGetProp(function, object, callee.name);
                if (gone != kJsNone)
                    land(gone);
                if (resolution.withs.data[i].receives)
                    emit2(JsOp_Move, receiver, object);
                else
                    emit1(JsOp_LoadUndefined, receiver);
                ends.push(jump(JsOp_Jump));
                land(skip);
                f->nextRegister = object;
            }
            if (resolution.binding != kJsNone)
                readBinding(scope, resolution.binding, function);
            else
                emitGetGlobal(JsOp_GetGlobal, function, callee.name);
            for (uint32_t i = 0; i < ends.count; ++i)
                land(ends.data[i]);
            ends.reset();
            resolution.withs.reset();
        } else {
            undefinedReceiver = true;
            expression(scope, node.first, function);
        }
        chainLink(node, function);
        uint32_t first = kJsNone;
        uint32_t count = arguments(scope, node, &first);
        setLine(node.first);
        f->line = node.line;
        nameCallee(node.first);
        bool direct = (node.flags & JsNodeFlag_DirectEval) != 0;
        uint32_t site = direct ? recordEvalSite(scope) : kJsNone;
        emitOp(direct ? JsOp_CallEval : JsOp_Call);
        emit(dst);
        emit(function);
        emit(undefinedReceiver ? kJsNone : receiver);
        emit(first);
        emit(count);
        if (direct)
            emit(site);
    }

    // Records the scopes around a direct eval at `scope`, those with environments, innermost first, with their
    // bindings, which the eval's code reaches, and returns the site's index among the code's (JsEvalSite).
    uint32_t recordEvalSite(uint32_t scope) {
        JsCode* code = f->code;
        uint32_t varScope = strictAt(scope) ? kJsNone : evalVarScope(scope);
        JsEvalSite site = {
            .firstScope = code->evalScopes.count,
            .scopeCount = 0,
            .varScope = kJsNone,
            .strict = strictAt(scope),
            .inParameters = f->inParameters,
            .inArrow = inArrow(scope),
        };
        bool function = false;
        for (uint32_t s = scope; s != kJsNone && scopes.data[s].kind != ScopeKind_Script; s = scopes.data[s].parent) {
            const Scope& current = scopes.data[s];
            if (current.kind == ScopeKind_Function && !current.arrow && !function) {
                function = true;
                site.newTarget = true;
            }
            if (!current.hasEnvironment)
                continue;
            if (s == varScope)
                site.varScope = site.scopeCount;
            JsEvalScope record = {
                .firstBinding = code->evalBindings.count,
                .bindingCount = 0,
                .kind = evalScopeKind(current.kind),
                .arrow = current.arrow,
                .method = current.method,
                .derived = current.derived,
                .field = current.field,
            };
            for (uint32_t i = 0; i < current.bindings.count; ++i) {
                const Binding& b = bindings.data[current.bindings.data[i]];
                bool forwarded = current.forwardsVars && (b.kind == BindingKind_Var || b.kind == BindingKind_Function);
                if (forwarded || (!b.captured && b.kind != BindingKind_Import))
                    continue;
                code->evalBindings.push({
                    .name = b.name,
                    .location = b.kind == BindingKind_Import ? b.entry : b.location,
                    .kind = b.kind,
                });
                ++record.bindingCount;
            }
            code->evalScopes.push(record);
            ++site.scopeCount;
        }
        code->evalSites.push(site);
        return code->evalSites.count - 1;
    }

    JsEvalScopeKind evalScopeKind(ScopeKind kind) const {
        switch (kind) {
            case ScopeKind_Function:
                return JsEvalScopeKind_Function;
            case ScopeKind_With:
                return JsEvalScopeKind_With;
            case ScopeKind_Module:
                return JsEvalScopeKind_Module;
            case ScopeKind_Body:
                return JsEvalScopeKind_Body;
            default:
                return JsEvalScopeKind_Block;
        }
    }

    // Makes a sloppy function's object of its direct evals' vars (BindingKind_EvalVars), whose properties are names
    // only: it has no prototype.
    void makeEvalVars(uint32_t scope, uint32_t binding) {
        uint32_t object = temp();
        uint32_t none = temp();
        emit2(JsOp_NewObject, object, 0);
        emit1(JsOp_LoadNull, none);
        emit2(JsOp_SetLiteralProto, object, none);
        writeBinding(scope, binding, object, true);
        f->nextRegister = object;
    }

    // Records the name of the callee of the call whose instruction comes next: a name, or a property's name.
    void nameCallee(uint32_t callee) {
        const JsNode& node = at(callee);
        bool named = node.kind == JsNodeKind_Identifier ||
            (node.kind == JsNodeKind_Member && (node.flags & JsNodeFlag_Private) == 0);
        if (named)
            f->code->callees.push({.pc = f->code->instructions.count, .name = node.name});
    }

    // An object literal's PropertyDefinitionEvaluation (ecma262/#sec-runtime-semantics-propertydefinitionevaluation).
    void objectLiteral(uint32_t scope, const JsNode& node, uint32_t dst) {
        uint32_t object = temp();
        uint32_t fields = 0;
        uint32_t protos = 0;
        for (uint32_t i = 0; i < node.listCount; ++i) {
            const JsNode& property = at(item(node, i));
            fields += property.kind != JsNodeKind_Spread ? 1 : 0;
            protos += property.kind != JsNodeKind_Spread && property.op == JsPropertyKind_Proto ? 1 : 0;
        }
        // A literal, which no pattern covers, sets its prototype once
        // (ecma262/#sec-object-initializer-static-semantics-early-errors).
        if (protos > 1) {
            fail("__proto__ is set twice", node.line);
            return;
        }
        emit2(JsOp_NewObject, object, fields);
        for (uint32_t i = 0; i < node.listCount; ++i) {
            const JsNode& property = at(item(node, i));
            uint32_t mark = f->nextRegister;
            if (property.kind == JsNodeKind_Spread) {
                emit3(JsOp_CopyDataProperties, object, value(scope, property.first, temp()), kJsNone);
                f->nextRegister = mark;
                continue;
            }
            if (at(property.second).kind == JsNodeKind_Default) {
                fail("a shorthand property's initializer is a pattern's, not a literal's", property.line);
                return;
            }
            const JsNode& keyNode = at(property.first);
            if (property.op == JsPropertyKind_Proto) {
                emit2(JsOp_SetLiteralProto, object, value(scope, property.second, temp()));
                f->nextRegister = mark;
                continue;
            }
            // A value of an identifier's name defines its property by name, through a cache of the shape it adds.
            if ((property.flags & JsNodeFlag_Computed) == 0 && keyNode.kind == JsNodeKind_Identifier &&
                    property.op == JsPropertyKind_Value) {
                nameFunction(property.second, keyNode.name);
                uint32_t v = value(scope, property.second, temp());
                if (at(property.second).kind == JsNodeKind_Function && (at(property.second).flags & JsNodeFlag_Method) != 0)
                    emit2(JsOp_SetHome, v, object);
                emitStore(JsOp_DefineNamedField, object, keyNode.name, v);
                f->nextRegister = mark;
                continue;
            }
            uint32_t key = temp();
            uint32_t keyName = kJsNone;
            if ((property.flags & JsNodeFlag_Computed) != 0) {
                // ToPropertyKey of a computed key comes before the value's evaluation
                // (ecma262/#sec-runtime-semantics-propertydefinitionevaluation).
                expression(scope, property.first, key);
                emit2(JsOp_ToKey, key, key);
            } else if (keyNode.kind == JsNodeKind_Identifier) {
                keyName = keyNode.name;
                emit2(JsOp_Load, key, nameConstant(keyNode.name));
            } else if (keyNode.kind == JsNodeKind_String) {
                emit2(JsOp_Load, key, stringConstant(keyNode.string));
            } else {
                emit2(JsOp_Load, key, constant(jsNumber(keyNode.number)));
            }
            if (keyName != kJsNone && property.op == JsPropertyKind_Value)
                nameFunction(property.second, keyName);
            else
                nameFunctionByKey(property.second, key, JsPropertyKind(property.op));
            uint32_t v = value(scope, property.second, temp());
            JsOp op = JsOp_DefineField;
            if (property.op == JsPropertyKind_Getter)
                op = JsOp_DefineGetter;
            else if (property.op == JsPropertyKind_Setter)
                op = JsOp_DefineSetter;
            if (property.second != kJsNone && at(property.second).kind == JsNodeKind_Function &&
                    (at(property.second).flags & JsNodeFlag_Method) != 0)
                emit2(JsOp_SetHome, v, object);
            emit3(op, object, key, v);
            f->nextRegister = mark;
        }
        emit2(JsOp_Move, dst, object);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Statements

    // A finally block, whose normal completion leaves the completion value of what it follows as it was, as a try
    // statement's evaluation (ecma262/#sec-try-statement-runtime-semantics-evaluation) replaces it, and whose abrupt
    // one keeps its own, which is undefined if the block's statements leave it empty.
    void finallyBlock(uint32_t scope, uint32_t index) {
        if (f->completion == kJsNone) {
            statement(scope, index);
            return;
        }
        uint32_t saved = temp();
        emit2(JsOp_Move, saved, f->completion);
        emit1(JsOp_LoadUndefined, f->completion);
        statement(scope, index);
        emit2(JsOp_Move, f->completion, saved);
        f->nextRegister = saved;
    }

    // Returns true if a statement's completion value is undefined where its body's is empty, as UpdateEmpty
    // (ecma262/#sec-updateempty) of undefined makes an if's, a loop's, a switch's, a try's and a with's.
    static bool completesUndefined(JsNodeKind kind) {
        return kind == JsNodeKind_If || kind == JsNodeKind_While || kind == JsNodeKind_DoWhile ||
            kind == JsNodeKind_For || kind == JsNodeKind_ForIn || kind == JsNodeKind_ForOf ||
            kind == JsNodeKind_Switch || kind == JsNodeKind_Try || kind == JsNodeKind_With;
    }

    void statement(uint32_t scope, uint32_t index) {
        if (index == kJsNone || failed)
            return;
        const JsNode& node = at(index);
        if (jsStackPassed(heap)) {
            fail("Maximum call stack size exceeded", node.line, PrJsErrorKind_RangeError);
            return;
        }
        setLine(index);
        uint32_t mark = f->nextRegister;
        // A script's or an eval's completion value starts undefined for a statement that gives one, which its body's
        // statements then set.
        if (f->completion != kJsNone && completesUndefined(node.kind))
            emit1(JsOp_LoadUndefined, f->completion);
        switch (node.kind) {
            case JsNodeKind_Empty:
            case JsNodeKind_Debugger:
            case JsNodeKind_FunctionDecl:
                if (const BlockFunction* hoisted = hoistedBlockFunction(index)) {
                    // FunctionDeclaration's evaluation, as Annex B changes it: the var takes the block's binding's
                    // value.
                    uint32_t v = temp();
                    readBinding(scope, findBinding(scope, hoisted->name), v);
                    const Scope& varScope = scopes.data[scopes.data[hoisted->block].function];
                    if (hoisted->var != kJsNone) {
                        writeBinding(scope, hoisted->var, v, false);
                    } else if (varScope.kind == ScopeKind_Eval && varScope.varTarget != kJsNone) {
                        // A sloppy eval's var is its caller's: the var scope's binding, or a property of the object of
                        // its evals' vars.
                        uint32_t existing = findBinding(varScope.varTarget, hoisted->name);
                        if (existing != kJsNone && bindings.data[existing].kind != BindingKind_Callee) {
                            writeBinding(scope, existing, v, false);
                        } else {
                            uint32_t object = temp();
                            readBinding(scope, findBinding(varScope.varTarget, nameEvalVars), object);
                            emitStore(JsOp_SetProp, object, hoisted->name, v);
                        }
                    } else {
                        emitOp(JsOp_SetGlobal);
                        emit(hoisted->name);
                        emit(v);
                        emit(JsGlobalSet_BlockFunction);
                    }
                    f->nextRegister = v;
                }
                break;
            case JsNodeKind_Import:
                break;
            case JsNodeKind_Export:
                exportStatement(scope, index);
                break;
            case JsNodeKind_ClassDecl: {
                uint32_t v = temp();
                compileClass(node.first, v);
                declareValue(scope, at(node.first).name, v, true, node.line);
                break;
            }
            case JsNodeKind_Expression:
                if (f->completion != kJsNone)
                    expression(scope, node.first, f->completion);
                else
                    effect(scope, node.first);
                break;
            case JsNodeKind_Var:
                for (uint32_t i = 0; i < node.listCount; ++i) {
                    const JsNode& declarator = at(item(node, i));
                    const JsNode& target = at(declarator.first);
                    if (declarator.second == kJsNone) {
                        if (node.op == JsDeclaration_Var)
                            continue;
                        if (node.op == JsDeclaration_Const)
                            fail("a constant without a value", declarator.line);
                    }
                    // A var's name resolves before its initializer evaluates
                    // (ecma262/#sec-variable-statement-runtime-semantics-evaluation), as a with's object may hold it.
                    if (node.op == JsDeclaration_Var && target.kind == JsNodeKind_Identifier) {
                        Target t = this->target(scope, declarator.first);
                        nameFunction(declarator.second, target.name);
                        uint32_t v = value(scope, declarator.second, temp());
                        writeTarget(scope, t, v);
                        f->nextRegister = mark;
                        continue;
                    }
                    uint32_t v = temp();
                    if (declarator.second == kJsNone) {
                        emit1(JsOp_LoadUndefined, v);
                    } else {
                        if (target.kind == JsNodeKind_Identifier)
                            nameFunction(declarator.second, target.name);
                        v = value(scope, declarator.second, v);
                    }
                    addDisposable(scope, node.op, v);
                    bindTarget(scope, declarator.first, v,
                        node.op == JsDeclaration_Var ? PatternMode_Var : PatternMode_Initialize);
                    f->nextRegister = mark;
                }
                break;
            case JsNodeKind_Return: {
                uint32_t v = temp();
                if (node.first == kJsNone)
                    emit1(JsOp_LoadUndefined, v);
                else if (unwindRunsFinally(0))
                    expression(scope, node.first, v);   // a finally block may assign the local that is the value
                else
                    v = value(scope, node.first, v);
                // An async generator returns what the value settles with (ecma262/#sec-return-statement).
                if (node.first != kJsNone && asyncGenerator())
                    v = emitAwait(v);
                unwind(0, scope);
                emitReturn(scope, v);
                reopen(0);
                break;
            }
            case JsNodeKind_If: {
                uint32_t otherwise = jumpOn(scope, node.first, false);
                f->nextRegister = mark;
                statement(scope, node.second);
                if (node.third != kJsNone) {
                    uint32_t end = jump(JsOp_Jump);
                    land(otherwise);
                    statement(scope, node.third);
                    land(end);
                } else {
                    land(otherwise);
                }
                break;
            }
            case JsNodeKind_Block: {
                uint32_t block = scopeOfNode.data[index];
                enterScope(block);
                beginDisposal(block);
                for (uint32_t i = 0; i < node.listCount; ++i)
                    statement(block, item(node, i));
                endDisposal(block);
                leaveScope(block);
                break;
            }
            case JsNodeKind_For:
                forLoop(scope, index);
                break;
            case JsNodeKind_ForIn:
            case JsNodeKind_ForOf:
                if (node.kind == JsNodeKind_ForOf)
                    forOf(scope, index);
                else
                    forIn(scope, index);
                break;
            case JsNodeKind_While:
            case JsNodeKind_DoWhile:
                whileLoop(scope, node);
                break;
            case JsNodeKind_Break:
            case JsNodeKind_Continue:
                breakOrContinue(scope, node);
                break;
            case JsNodeKind_Throw: {
                uint32_t v = value(scope, node.first, temp());
                emit1(JsOp_Throw, v);
                break;
            }
            case JsNodeKind_Try:
                tryStatement(scope, index);
                break;
            case JsNodeKind_Labeled: {
                f->labels.push(node.name);
                const JsNode& body = at(node.first);
                bool loop = body.kind == JsNodeKind_For || body.kind == JsNodeKind_ForIn ||
                    body.kind == JsNodeKind_ForOf || body.kind == JsNodeKind_While || body.kind == JsNodeKind_DoWhile;
                if (body.kind == JsNodeKind_Labeled || loop) {
                    statement(scope, node.first);
                    break;
                }
                // A labeled statement that is not a loop: `break label` leaves it.
                Context context = {.kind = ContextKind_Label, .finallyNode = kJsNone};
                context.labelStart = labelsAt(&context);
                f->contexts.push(context);
                statement(scope, node.first);
                Context done = f->contexts.last();
                f->contexts.pop();
                for (uint32_t i = 0; i < done.breaks.count; ++i)
                    land(done.breaks.data[i].at);
                done.breaks.reset();
                break;
            }
            case JsNodeKind_Switch:
                switchStatement(scope, index);
                break;
            case JsNodeKind_With: {
                uint32_t object = value(scope, node.first, temp());
                uint32_t with = scopeOfNode.data[index];
                enterScope(with);
                // A primitive converts to an object where HasProperty (ecma262/#sec-hasproperty) and GetProp read it.
                writeBinding(with, findBinding(with, nameWith), object, true);
                statement(with, node.second);
                leaveScope(with);
                break;
            }
            default:
                fail("unsupported statement", node.line);
                break;
        }
        f->nextRegister = mark;
    }

    // Moves the labels that wait for the next loop or statement into its context.
    uint32_t labelsAt(Context* context) {
        context->labelStart = labelPool.count;
        context->labelCount = f->labels.count;
        labelPool.append(f->labels.data, f->labels.count);
        f->labels.clear();
        return context->labelStart;
    }
    RawArray<uint32_t> labelPool;

    // Initializes a declared name with `v`.
    void declareValue(uint32_t scope, uint32_t name, uint32_t v, bool lexical, uint32_t line) {
        Resolution resolution = {};
        resolve(scope, name, &resolution, false);
        uint32_t binding = resolution.binding;
        // A var's initializer assigns as any reference does, to an object on the way that holds the name: a with's, or
        // a function's eval vars.
        bool objects = resolution.withs.count != 0;
        resolution.withs.reset();
        if (binding == kJsNone && (lexical || !objects)) {
            emitOp(JsOp_SetGlobal);
            emit(name);
            emit(v);
            emit(lexical ? JsGlobalSet_Initialize : JsGlobalSet_Sloppy);
            return;
        }
        if (lexical)
            writeBinding(scope, binding, v, true);
        else
            writeName(scope, name, v, line);
    }

    // Runs an export's declaration, or a default export's expression or class, which initializes its binding
    // (ecma262/#sec-exports-runtime-semantics-evaluation). An anonymous default is named default.
    void exportStatement(uint32_t scope, uint32_t index) {
        const JsNode& node = at(index);
        if (node.first == kJsNone)
            return;
        const JsNode& exported = at(node.first);
        if ((node.flags & JsNodeFlag_Default) == 0 || exported.kind == JsNodeKind_FunctionDecl) {
            statement(scope, node.first);
            return;
        }
        uint32_t v = temp();
        if (exported.kind == JsNodeKind_ClassDecl) {
            if (at(exported.first).name != kJsNone) {
                statement(scope, node.first);
                return;
            }
            nameFunction(exported.first, nameDefaultExport);
            compileClass(exported.first, v);
        } else {
            nameFunction(node.first, nameDefaultExport);
            v = value(scope, node.first, v);
        }
        writeBinding(scope, findBinding(scope, nameDefaultBinding), v, true);
    }

    // DisposeResources (ecma262/#sec-disposeresources) of the capability in `capability`, with a completion that throws
    // the exception in `exception`, or a normal one for kJsNone: what it leaves throws. An async disposal awaits what
    // its resources' methods give, and what an await rejects with joins its completion.
    void emitDisposal(uint32_t capability, bool async, uint32_t exception) {
        uint32_t mark = f->nextRegister;
        uint32_t thrown = exception != kJsNone ? 1 : 0;
        uint32_t thrownValue = exception != kJsNone ? exception : capability;
        if (!async) {
            emit3(JsOp_Dispose, capability, thrownValue, thrown);
            return;
        }
        emit3(JsOp_DisposeBegin, capability, thrownValue, thrown);
        uint32_t top = here();
        uint32_t awaits = temp();
        uint32_t awaited = temp();
        emit3(JsOp_DisposeStep, awaits, capability, awaited);
        uint32_t done = jump(JsOp_JumpIfFalse, awaits);
        uint32_t start = here();
        emitAwait(awaited);
        uint32_t stop = here();
        emit1(JsOp_Jump, top);
        uint32_t handler = here();
        uint32_t rejection = temp();
        emit3(JsOp_DisposeAwaited, capability, rejection, 1);
        emit1(JsOp_Jump, top);
        f->code->handlers.push({start, stop, handler, rejection});
        land(done);
        emit1(JsOp_DisposeEnd, capability);
        f->nextRegister = mark;
    }

    // Begins a disposing scope's resources: its capability, and the context that disposes of them as code leaves it.
    void beginDisposal(uint32_t scope) {
        Scope& s = scopes.data[scope];
        if (!s.disposes)
            return;
        s.disposer = temp();
        emit1(JsOp_DisposeCapability, s.disposer);
        uint32_t tryIndex = f->tries.count;
        f->tries.push({here(), {}});
        finallyScopes.resize(f->tries.count);
        f->contexts.push({
            .kind = ContextKind_Dispose,
            .finallyNode = kJsNone,
            .tryIndex = tryIndex,
            .iterator = s.disposer,
            .async = s.disposesAsync,
        });
    }

    // Ends a disposing scope where its code completes: it disposes of its resources, and its handler disposes of them
    // when an exception leaves the scope, and throws what that leaves.
    void endDisposal(uint32_t scope) {
        const Scope& s = scopes.data[scope];
        if (!s.disposes)
            return;
        Context context = f->contexts.last();
        PR_ASSERT(context.kind == ContextKind_Dispose);
        PR_ASSERT(context.breaks.count == 0 && context.continues.count == 0);
        f->contexts.pop();
        context.breaks.reset();
        context.continues.reset();
        closeSegment(context.tryIndex);
        emitDisposal(s.disposer, s.disposesAsync, kJsNone);
        uint32_t end = jump(JsOp_Jump);
        uint32_t handler = here();
        uint32_t exception = temp();
        emitDisposal(s.disposer, s.disposesAsync, exception);
        TryRecord& record = f->tries.data[context.tryIndex];
        for (uint32_t i = 0; i < record.segments.count; ++i)
            f->code->handlers.push({record.segments.data[i].start, record.segments.data[i].end, handler, exception});
        record.segments.reset();
        land(end);
    }

    // Emits what leaving the innermost contexts down to `stop` requires: popping environments, and running finally
    // blocks, outside the handlers of the tries that it leaves. Returns true if unwinding to `depth` runs a finally
    // block, whose code may assign a local that a value of the unwinding is in.
    bool unwindRunsFinally(uint32_t depth) const {
        for (uint32_t i = f->contexts.count; i-- > depth;) {
            const Context& context = f->contexts.data[i];
            if (context.kind == ContextKind_Try && context.finallyNode != kJsNone)
                return true;
        }
        return false;
    }

    void unwind(uint32_t depth, uint32_t scope) {
        (void)scope;
        for (uint32_t i = f->contexts.count; i-- > depth;) {
            Context& context = f->contexts.data[i];
            if (context.kind == ContextKind_Environment) {
                emitOp(JsOp_PopEnv);
            } else if (context.kind == ContextKind_Dispose) {
                // The disposal is outside the scope's handler, which would dispose again.
                closeSegment(context.tryIndex);
                emitDisposal(context.iterator, context.async, kJsNone);
            } else if (context.kind == ContextKind_Iterator) {
                // The close is outside the loop's or the pattern's handler, which would close the iterator again.
                closeSegment(context.tryIndex);
                uint32_t finished = context.done != kJsNone ? jump(JsOp_JumpIfTrue, context.done) : kJsNone;
                if (context.async)
                    asyncIteratorClose(context.iterator, false);
                else
                    emit1(JsOp_IteratorClose, context.iterator);
                if (finished != kJsNone)
                    land(finished);
            } else if (context.kind == ContextKind_Try) {
                closeSegment(context.tryIndex);
                if (context.finallyNode != kJsNone) {
                    // The finally block runs with the contexts outside its try, and restored after.
                    RawArray<Context> saved{};
                    uint32_t count = f->contexts.count;
                    saved.append(f->contexts.data + i, count - i);
                    f->contexts.count = i;
                    uint32_t finallyScope = finallyScopes.data[context.tryIndex];
                    finallyBlock(finallyScope, context.finallyNode);
                    f->contexts.count = i;
                    f->contexts.append(saved.data, saved.count);
                    saved.reset();
                }
            }
        }
    }

    // Reopens the segments that unwinding closed, for the code after the jump that left them.
    void reopen(uint32_t depth) {
        for (uint32_t i = depth; i < f->contexts.count; ++i) {
            const Context& context = f->contexts.data[i];
            if (context.kind == ContextKind_Try || context.kind == ContextKind_Iterator ||
                    context.kind == ContextKind_Dispose)
                f->tries.data[context.tryIndex].segmentStart = here();
        }
    }

    RawArray<uint32_t> finallyScopes;   // by try record: the scope that its finally block compiles in

    void closeSegment(uint32_t tryIndex) {
        TryRecord& record = f->tries.data[tryIndex];
        if (record.segmentStart != kJsNone && record.segmentStart < here())
            record.segments.push({record.segmentStart, here(), 0, 0});
        record.segmentStart = kJsNone;
    }

    // Returns the context that a break or continue reaches, or kJsNone. The contexts that it leaves on the way, an
    // environment, a try, an iterator or a disposing scope, are no targets: the jump unwinds them.
    uint32_t findTarget(const JsNode& node, bool isContinue) {
        for (uint32_t i = f->contexts.count; i-- > 0;) {
            const Context& context = f->contexts.data[i];
            if (context.kind == ContextKind_Environment || context.kind == ContextKind_Try ||
                    context.kind == ContextKind_Iterator || context.kind == ContextKind_Dispose)
                continue;
            if (isContinue && context.kind != ContextKind_Loop)
                continue;
            if (node.name == kJsNone) {
                if (context.kind == ContextKind_Label)
                    continue;
                return i;
            }
            for (uint32_t l = 0; l < context.labelCount; ++l) {
                if (labelPool.data[context.labelStart + l] == node.name)
                    return i;
            }
        }
        return kJsNone;
    }

    // A break (ecma262/#sec-break-statement) or a continue (ecma262/#sec-continue-statement).
    void breakOrContinue(uint32_t scope, const JsNode& node) {
        bool isContinue = node.kind == JsNodeKind_Continue;
        uint32_t target = findTarget(node, isContinue);
        if (target == kJsNone) {
            fail(isContinue ? "continue outside a loop" : "break outside a loop", node.line);
            return;
        }
        unwind(target + 1, scope);
        uint32_t operand = jump(JsOp_Jump);
        Context& context = f->contexts.data[target];
        (isContinue ? context.continues : context.breaks).push({operand});
        reopen(target + 1);
    }

    // Runs a loop's body in a context, so that breaks and continues reach it, and lands them.
    void loopBody(uint32_t scope, uint32_t body, uint32_t* continueTarget, RawArray<Patch>* breaks,
            RawArray<Patch>* continues) {
        Context context = {.kind = ContextKind_Loop, .finallyNode = kJsNone};
        labelsAt(&context);
        f->contexts.push(context);
        statement(scope, body);
        Context done = f->contexts.last();
        f->contexts.pop();
        *continueTarget = here();
        breaks->append(done.breaks.data, done.breaks.count);
        continues->append(done.continues.data, done.continues.count);
        done.breaks.reset();
        done.continues.reset();
    }

    void landAll(RawArray<Patch>* patches, uint32_t target) {
        for (uint32_t i = 0; i < patches->count; ++i)
            patch(patches->data[i].at, target);
        patches->reset();
    }

    // A while (ecma262/#sec-while-statement) or a do-while loop. Its condition comes after its body, which a while loop
    // jumps to first, so that each iteration ends in one jump.
    void whileLoop(uint32_t scope, const JsNode& node) {
        RawArray<Patch> breaks{};
        RawArray<Patch> continues{};
        uint32_t entry = node.kind == JsNodeKind_While ? jump(JsOp_Jump) : kJsNone;
        uint32_t top = here();
        uint32_t continueTarget = 0;
        loopBody(scope, node.fourth, &continueTarget, &breaks, &continues);
        landAll(&continues, here());
        if (entry != kJsNone)
            land(entry);
        emitOp(JsOp_Safepoint);
        patch(jumpOn(scope, node.first, true), top);
        landAll(&breaks, here());
    }

    // A for loop (ecma262/#sec-for-statement): its ForBodyEvaluation (ecma262/#sec-forbodyevaluation), with a copy of
    // its let bindings for each iteration.
    void forLoop(uint32_t scope, uint32_t index) {
        const JsNode& node = at(index);
        uint32_t loop = scopeOfNode.data[index];
        uint32_t inner = loop != kJsNone ? loop : scope;
        if (loop != kJsNone) {
            enterScope(loop);
            beginDisposal(loop);
        }
        if (node.first != kJsNone) {
            if (at(node.first).kind == JsNodeKind_Var)
                statement(inner, node.first);
            else
                expression(inner, node.first, temp());
        }
        // The first iteration has a copy too, so that closures of the initializers keep the bindings they saw.
        if (loop != kJsNone && scopes.data[loop].hasEnvironment)
            emitOp(JsOp_CopyEnv);
        RawArray<Patch> breaks{};
        RawArray<Patch> continues{};
        // The condition comes after the body and the update, which the first iteration jumps past to it, so that each
        // iteration ends in one jump.
        uint32_t entry = node.second != kJsNone ? jump(JsOp_Jump) : kJsNone;
        uint32_t top = here();
        uint32_t continueTarget = 0;
        loopBody(inner, node.fourth, &continueTarget, &breaks, &continues);
        landAll(&continues, here());
        // Each iteration has its own copy of the loop's bindings, which closures of the iteration keep.
        if (loop != kJsNone && scopes.data[loop].hasEnvironment)
            emitOp(JsOp_CopyEnv);
        if (node.third != kJsNone)
            effect(inner, node.third);
        if (entry != kJsNone)
            land(entry);
        emitOp(JsOp_Safepoint);
        if (node.second != kJsNone)
            patch(jumpOn(inner, node.second, true), top);
        else
            emit1(JsOp_Jump, top);
        landAll(&breaks, here());
        if (loop != kJsNone) {
            endDisposal(loop);
            leaveScope(loop);
        }
    }

    // AddDisposableResource (ecma262/#sec-adddisposableresource) of a using declaration's value, in `v`, to the
    // resources of its scope.
    void addDisposable(uint32_t scope, uint32_t declaration, uint32_t v) {
        if (declaration != JsDeclaration_Using && declaration != JsDeclaration_AwaitUsing)
            return;
        uint32_t hint = declaration == JsDeclaration_AwaitUsing ? JsDisposeHint_Async : JsDisposeHint_Sync;
        emit3(JsOp_AddDisposable, scopes.data[scope].disposer, v, hint);
    }

    // Assigns a for-in's or a for-of's value to its head, a declaration or a target, and runs its body.
    void forInOfBody(uint32_t scope, uint32_t index, uint32_t item) {
        const JsNode& node = at(index);
        uint32_t loop = scopeOfNode.data[index];
        uint32_t inner = scope;
        if (loop != kJsNone) {
            openScope(loop);
            beginDisposal(loop);
            inner = loop;
        }
        const JsNode& head = at(node.first);
        if (head.kind == JsNodeKind_Var) {
            const JsNode& declarator = at(this->item(head, 0));
            addDisposable(inner, head.op, item);
            bindTarget(inner, declarator.first, item,
                head.op == JsDeclaration_Var ? PatternMode_Var : PatternMode_Initialize);
        } else {
            bindTarget(inner, node.first, item, PatternMode_Assign);
        }
        statement(inner, node.fourth);
        if (loop != kJsNone) {
            endDisposal(loop);
            leaveScope(loop);
        }
    }

    // Evaluates a for-in's or a for-of's object, in an environment of the head's lexical names, which stay in their
    // temporal dead zone (ForIn/OfHeadEvaluation, ecma262/#sec-runtime-semantics-forinofheadevaluation). It allocates
    // the names' locations, which each iteration's environment then has too (forInOfBody).
    uint32_t headObject(uint32_t scope, uint32_t index) {
        uint32_t loop = scopeOfNode.data[index];
        uint32_t object = temp();
        if (loop == kJsNone)
            return value(scope, at(index).second, object);
        enterScope(loop);
        uint32_t result = value(loop, at(index).second, object);
        if (result != object)
            emit2(JsOp_Move, object, result);
        leaveScope(loop);
        return object;
    }

    // A for-in loop: ForIn/OfHeadEvaluation (ecma262/#sec-runtime-semantics-forinofheadevaluation) of its object, and
    // the body for each key.
    void forIn(uint32_t scope, uint32_t index) {
        const JsNode& node = at(index);
        const JsNode& head = at(node.first);
        if (head.kind == JsNodeKind_Var && at(item(head, 0)).second != kJsNone) {
            // Annex B: a sloppy var's initializer, which the loop's object follows.
            const JsNode& declarator = at(item(head, 0));
            uint32_t mark = f->nextRegister;
            nameFunction(declarator.second, at(declarator.first).name);
            bindTarget(scope, declarator.first, value(scope, declarator.second, temp()), PatternMode_Var);
            f->nextRegister = mark;
        }
        uint32_t iterator = temp();
        uint32_t object = headObject(scope, index);
        emit2(JsOp_ForInStart, iterator, object);
        uint32_t top = here();
        uint32_t item = temp();
        emit3(JsOp_ForInNext, item, iterator, 0);
        uint32_t exit = lastOperand();
        // The loop's context encloses each iteration's environment, so that a break or continue pops it.
        Context context = {.kind = ContextKind_Loop, .finallyNode = kJsNone};
        labelsAt(&context);
        f->contexts.push(context);
        uint32_t loopContext = f->contexts.count - 1;
        forInOfBody(scope, index, item);
        Context done = f->contexts.data[loopContext];
        f->contexts.pop();
        landAll(&done.continues, here());
        emitOp(JsOp_Safepoint);
        emit1(JsOp_Jump, top);
        patch(exit, here());
        landAll(&done.breaks, here());
    }

    // ForIn/OfBodyEvaluation
    // (ecma262/#sec-runtime-semantics-forin-div-ofbodyevaluation-lhs-stmt-iterator-lhskind-labelset) of for-of: each
    // value of the iterator, until it is done. A break of the loop, and a return or a jump past it, close the iterator,
    // and so does an exception of the head's assignment or of the body, which a handler takes and throws again; an
    // exception of the iterator's own next does not. A step of `for await`'s iterator: its next, whose result the frame
    // awaits, and whose value goes to `item` unless it is done
    // (ecma262/#sec-runtime-semantics-forin-div-ofbodyevaluation-lhs-stmt-iterator-lhskind-labelset). Returns the
    // location of the target that a done result jumps to.
    uint32_t asyncIteratorStep(uint32_t iterator, uint32_t item) {
        uint32_t mark = f->nextRegister;
        uint32_t result = temp();
        emitOp(JsOp_Call);
        emit(result);
        emit(iterator + 1);
        emit(iterator);
        emit(f->nextRegister);
        emit(0);
        uint32_t settled = emitAwait(result);
        emit1(JsOp_RequireObject, settled);
        uint32_t done = temp();
        emitGetProp(done, settled, heap->nameDone);
        uint32_t exit = jump(JsOp_JumpIfTrue, done);
        emitGetProp(item, settled, heap->nameValue);
        f->nextRegister = mark;
        return exit;
    }

    void forOf(uint32_t scope, uint32_t index) {
        uint32_t iterator = temp();
        temp();                                 // the iterator's next
        uint32_t object = headObject(scope, index);
        bool async = (at(index).flags & JsNodeFlag_Async) != 0;
        emit3(JsOp_GetIterator, iterator, object, async ? 1 : 0);
        uint32_t savedEnv = temp();
        emit1(JsOp_SaveEnv, savedEnv);
        uint32_t tryIndex = f->tries.count;
        f->tries.push({kJsNone, {}});
        finallyScopes.resize(f->tries.count);
        Context closing = {
            .kind = ContextKind_Iterator,
            .finallyNode = kJsNone,
            .tryIndex = tryIndex,
            .iterator = iterator,
            .async = async,
        };
        f->contexts.push(closing);
        uint32_t top = here();
        uint32_t item = temp();
        uint32_t exit = 0;
        if (async) {
            exit = asyncIteratorStep(iterator, item);
        } else {
            emit3(JsOp_IteratorStep, item, iterator, 0);
            exit = lastOperand();
        }
        f->tries.data[tryIndex].segmentStart = here();
        Context context = {.kind = ContextKind_Loop, .finallyNode = kJsNone};
        labelsAt(&context);
        f->contexts.push(context);
        uint32_t loopContext = f->contexts.count - 1;
        forInOfBody(scope, index, item);
        closeSegment(tryIndex);
        Context done = f->contexts.data[loopContext];
        f->contexts.pop();
        landAll(&done.continues, here());
        emitOp(JsOp_Safepoint);
        emit1(JsOp_Jump, top);
        // A break of the loop leaves the iterator unfinished, so it closes it.
        landAll(&done.breaks, here());
        if (async)
            asyncIteratorClose(iterator, false);
        else
            emit1(JsOp_IteratorClose, iterator);
        uint32_t end = jump(JsOp_Jump);
        // An exception of the head or the body: the iterator closes, and the exception goes on.
        uint32_t handlerStart = here();
        uint32_t exception = temp();
        emit1(JsOp_RestoreEnv, savedEnv);
        if (async)
            asyncIteratorClose(iterator, true);
        else
            emit1(JsOp_IteratorCloseQuiet, iterator);
        emit1(JsOp_Throw, exception);
        TryRecord& record = f->tries.data[tryIndex];
        for (uint32_t i = 0; i < record.segments.count; ++i)
            f->code->handlers.push({
                record.segments.data[i].start, record.segments.data[i].end, handlerStart,
                exception,
            });
        record.segments.reset();
        f->contexts.pop();
        patch(exit, here());
        land(end);
    }

    // A switch (ecma262/#sec-switch-statement): its CaseBlockEvaluation
    // (ecma262/#sec-runtime-semantics-caseblockevaluation).
    void switchStatement(uint32_t scope, uint32_t index) {
        const JsNode& node = at(index);
        uint32_t discriminant = value(scope, node.first, temp());
        if (discriminant != f->nextRegister - 1) {
            uint32_t copy = temp();
            emit2(JsOp_Move, copy, discriminant);
            discriminant = copy;
        }
        uint32_t block = scopeOfNode.data[index];
        enterScope(block);
        RawArray<uint32_t> bodies{};
        uint32_t defaultCase = kJsNone;
        uint32_t matched = temp();
        for (uint32_t i = 0; i < node.listCount; ++i) {
            const JsNode& clause = at(item(node, i));
            if (clause.first == kJsNone) {
                defaultCase = i;
                bodies.push(0);
                continue;
            }
            uint32_t test = value(block, clause.first, temp());
            emit3(JsOp_StrictEq, matched, discriminant, test);
            bodies.push(jump(JsOp_JumpIfTrue, matched));
        }
        uint32_t noMatch = jump(JsOp_Jump);
        Context context = {.kind = ContextKind_Switch, .finallyNode = kJsNone};
        labelsAt(&context);
        f->contexts.push(context);
        for (uint32_t i = 0; i < node.listCount; ++i) {
            const JsNode& clause = at(item(node, i));
            if (i == defaultCase)
                land(noMatch);
            else
                land(bodies.data[i]);
            for (uint32_t j = 0; j < clause.listCount; ++j)
                statement(block, item(clause, j));
        }
        if (defaultCase == kJsNone)
            land(noMatch);
        Context done = f->contexts.last();
        f->contexts.pop();
        landAll(&done.breaks, here());
        done.continues.reset();
        bodies.reset();
        leaveScope(block);
    }

    // A try statement (ecma262/#sec-try-statement-runtime-semantics-evaluation).
    void tryStatement(uint32_t scope, uint32_t index) {
        const JsNode& node = at(index);
        uint32_t savedEnv = temp();
        emit1(JsOp_SaveEnv, savedEnv);
        uint32_t tryIndex = f->tries.count;
        f->tries.push({here(), {}});
        finallyScopes.resize(f->tries.count);
        finallyScopes.data[tryIndex] = scope;
        // The finally covers the try block and the catch block, and the catch covers the try block alone.
        uint32_t finallyTry = kJsNone;
        if (node.third != kJsNone) {
            finallyTry = tryIndex;
            Context context = {.kind = ContextKind_Try, .finallyNode = node.third, .tryIndex = finallyTry};
            f->contexts.push(context);
        }
        uint32_t catchTry = kJsNone;
        if (node.second != kJsNone) {
            catchTry = f->tries.count;
            f->tries.push({here(), {}});
            finallyScopes.resize(f->tries.count);
            finallyScopes.data[catchTry] = scope;
            Context context = {.kind = ContextKind_Try, .finallyNode = kJsNone, .tryIndex = catchTry};
            f->contexts.push(context);
        }

        statement(scope, node.first);

        RawArray<uint32_t> ends{};
        if (catchTry != kJsNone) {
            f->contexts.pop();
            closeSegment(catchTry);
            if (finallyTry != kJsNone) {
                // The try block completed: its finally runs outside the finally's own handler.
                closeSegment(finallyTry);
                f->contexts.pop();
                finallyBlock(scope, node.third);
                Context context = {.kind = ContextKind_Try, .finallyNode = node.third, .tryIndex = finallyTry};
                f->contexts.push(context);
            }
            ends.push(jump(JsOp_Jump));
            // The catch block.
            uint32_t handlerStart = here();
            if (finallyTry != kJsNone)
                f->tries.data[finallyTry].segmentStart = here();
            uint32_t exception = temp();
            emit1(JsOp_RestoreEnv, savedEnv);
            // The catch block's completion value is its own, undefined where it is empty, whatever the try block's was
            // when it threw (ecma262/#sec-runtime-semantics-catchclauseevaluation).
            if (f->completion != kJsNone)
                emit1(JsOp_LoadUndefined, f->completion);
            uint32_t handlerScope = scopeOfNode.data[index];
            enterScope(handlerScope);
            if (node.fourth != kJsNone)
                bindTarget(handlerScope, node.fourth, exception, PatternMode_Initialize);
            const JsNode& handlerBlock = at(node.second);
            uint32_t block = scopeOfNode.data[node.second];
            enterScope(block);
            beginDisposal(block);
            for (uint32_t i = 0; i < handlerBlock.listCount; ++i)
                statement(block, item(handlerBlock, i));
            endDisposal(block);
            leaveScope(block);
            leaveScope(handlerScope);
            TryRecord& record = f->tries.data[catchTry];
            for (uint32_t i = 0; i < record.segments.count; ++i)
                f->code->handlers.push({
                    record.segments.data[i].start, record.segments.data[i].end, handlerStart,
                    exception,
                });
            record.segments.reset();
        }
        if (finallyTry != kJsNone) {
            f->contexts.pop();
            closeSegment(finallyTry);
            finallyBlock(scope, node.third);
            ends.push(jump(JsOp_Jump));
            // The finally block when an exception leaves the try or the catch: it runs, then rethrows.
            uint32_t handlerStart = here();
            uint32_t exception = temp();
            emit1(JsOp_RestoreEnv, savedEnv);
            finallyBlock(scope, node.third);
            emit1(JsOp_Throw, exception);
            TryRecord& record = f->tries.data[finallyTry];
            for (uint32_t i = 0; i < record.segments.count; ++i)
                f->code->handlers.push({
                    record.segments.data[i].start, record.segments.data[i].end, handlerStart,
                    exception,
                });
            record.segments.reset();
        }
        for (uint32_t i = 0; i < ends.count; ++i)
            land(ends.data[i]);
        ends.reset();
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Functions

    // Returns `v` (ecma262/#sec-return-statement), or in a derived constructor, what a return of `v` gives: an object,
    // or its this.
    void emitReturn(uint32_t scope, uint32_t v) {
        if (!f->derived) {
            emit1(JsOp_Return, v);
            return;
        }
        uint32_t self = temp();
        readPseudo(scope, nameThis, self, false);
        emit2(JsOp_DerivedReturn, v, self);
        f->nextRegister = self;
    }

    // Compiles a class's constructor that it does not write: a base class's makes its object, and a derived class's
    // constructs with its parent, both with the class's fields. The interpreter runs either without code.
    uint32_t compileDefaultConstructor(bool derived, uint32_t name) {
        JsCode* code = static_cast<JsCode*>(jsAllocate(heap, JsCellKind_Code, sizeof(JsCode)));
        code->source = source;
        code->name = name;
        code->flags = JsCodeFlag_Strict | JsCodeFlag_ClassConstructor | JsCodeFlag_DefaultConstructor;
        if (derived)
            code->flags |= JsCodeFlag_Derived;
        code->registerCount = kJsRegisterFirstParameter;
        code->instructions.push({.handler = jsOpHandler(JsOp_Return), .a = kJsRegisterThis});
        code->lines.push(f->line);
        uint32_t function = f->code->functions.count;
        f->code->functions.push(code);
        return function;
    }

    // Loads the key of a property that is not computed into `dst`.
    void loadKey(const JsNode& keyNode, uint32_t dst) {
        if (keyNode.kind == JsNodeKind_Identifier)
            emit2(JsOp_Load, dst, nameConstant(keyNode.name));
        else if (keyNode.kind == JsNodeKind_String)
            emit2(JsOp_Load, dst, stringConstant(keyNode.string));
        else
            emit2(JsOp_Load, dst, constant(jsNumber(keyNode.number)));
    }

    // ClassDefinitionEvaluation (ecma262/#sec-runtime-semantics-classdefinitionevaluation): the constructor and its
    // prototype, the methods and accessors in order, then the class's own name, then the static fields and blocks in
    // order. The fields of instances are their initializers, which the constructor runs.
    void compileClass(uint32_t index, uint32_t dst) {
        const JsNode& node = at(index);
        uint32_t block = scopeOfNode.data[index];
        enterScope(block);
        // Each evaluation of the class makes its private names anew, each once, as a getter and a setter share one.
        JsHashTable made{};
        for (uint32_t i = 0; i < node.listCount; ++i) {
            const JsNode& element = at(item(node, i));
            if ((element.flags & JsNodeFlag_Private) == 0)
                continue;
            uint32_t name = at(element.first).name;
            uint32_t* seen = made.findOrInsert(uintptr_t(name) + 1, 0);
            if (*seen != 0)
                continue;
            *seen = 1;
            uint32_t symbol = temp();
            emit2(JsOp_NewPrivateName, symbol, constant(jsCellValue(jsNameString(heap, name))));
            writeBinding(block, findBinding(block, name), symbol, true);
            f->nextRegister = symbol;
        }
        made.reset();
        uint32_t heritage = kJsNone;
        if (node.first != kJsNone)
            heritage = value(block, node.first, temp());
        // The constructor is named for the class, or for what an anonymous class is assigned to.
        uint32_t name = node.name != kJsNone ? node.name : inferredName(index);
        uint32_t function = 0;
        if (node.second != kJsNone) {
            if (name != kJsNone)
                *inferredNames.findOrInsert(uintptr_t(node.second) + 1, name) = name;
            function = compileFunctionCode(node.second);
        } else {
            function = compileDefaultConstructor(node.first != kJsNone, name);
        }
        // A class's constructor's source text is the class's.
        setSourceText(f->code->functions.data[function], node);
        uint32_t constructor = temp();
        uint32_t prototype = temp();
        emit3(JsOp_NewClass, constructor, function, heritage);
        // An anonymous class takes its name before its static elements run, which may replace it.
        emitKeyName(index, constructor);
        // The static elements wait for the class's name: each field's key and initializer, and each block.
        struct Static {
            uint32_t key;
            uint32_t function;
            bool block;
        };
        RawArray<Static> statics{};
        for (uint32_t i = 0; i < node.listCount && !failed; ++i) {
            const JsNode& element = at(item(node, i));
            bool isStatic = (element.flags & JsNodeFlag_Static) != 0;
            uint32_t home = isStatic ? constructor : prototype;
            if (element.op == JsPropertyKind_StaticBlock) {
                uint32_t fn = temp();
                compileFunction(element.second, fn);
                emit2(JsOp_SetHome, fn, constructor);
                statics.push({kJsNone, fn, true});
                continue;
            }
            uint32_t key = temp();
            const JsNode& keyNode = at(element.first);
            bool isPrivate = (element.flags & JsNodeFlag_Private) != 0;
            if ((element.flags & JsNodeFlag_Computed) != 0) {
                uint32_t v = value(block, element.first, temp());
                emit2(JsOp_ToKey, key, v);
                f->nextRegister = key + 1;
            } else {
                if (isPrivate)
                    readName(block, keyNode.name, key, false);
                else
                    loadKey(keyNode, key);
                // A field's anonymous function is named for its key, as a method is.
                uint32_t named = element.second;
                if (element.op == JsPropertyKind_Field && element.second != kJsNone)
                    named = at(element.second).first;
                if (keyNode.kind == JsNodeKind_Identifier)
                    nameFunction(named, keyNode.name);
            }
            if (element.op == JsPropertyKind_Field) {
                uint32_t fn = temp();
                if (element.second != kJsNone) {
                    compileFunction(element.second, fn);
                    emit2(JsOp_SetHome, fn, home);
                } else {
                    emit1(JsOp_LoadUndefined, fn);
                }
                if (isStatic) {
                    statics.push({key, fn, false});
                } else {
                    emit3(JsOp_AddField, constructor, key, fn);
                    f->nextRegister = key;
                }
                continue;
            }
            uint32_t fn = temp();
            compileFunction(element.second, fn);
            if (isPrivate) {
                // A static private method is the constructor's now, and an instance's is each instance's. A static
                // accessor's second half joins its first's element.
                uint32_t kind = element.op;
                for (uint32_t j = 0; isStatic && j < i; ++j) {
                    const JsNode& other = at(item(node, j));
                    if ((other.flags & (JsNodeFlag_Static | JsNodeFlag_Private)) ==
                            (JsNodeFlag_Static | JsNodeFlag_Private) && at(other.first).name == keyNode.name &&
                            (other.op == JsPropertyKind_Getter || other.op == JsPropertyKind_Setter))
                        kind |= kJsPrivatePairHalf;
                }
                emitOp(isStatic ? JsOp_DefinePrivateMethod : JsOp_AddPrivateMethod);
                emit(constructor);
                emit(key);
                emit(fn);
                emit(kind);
                f->nextRegister = key;
                continue;
            }
            emitOp(JsOp_DefineMethod);
            emit(home);
            emit(key);
            emit(fn);
            emit(element.op);
            // The registers of the static elements, which are below the key's, stay until they run.
            f->nextRegister = key;
        }
        if (node.name != kJsNone)
            writeBinding(block, findBinding(block, node.name), constructor, true);
        for (uint32_t i = 0; i < statics.count; ++i) {
            const Static& s = statics.data[i];
            uint32_t result = temp();
            if (s.block) {
                emitOp(JsOp_Call);
                emit(result);
                emit(s.function);
                emit(constructor);
                emit(f->nextRegister);
                emit(0);
                continue;
            }
            uint32_t skip = jump(JsOp_JumpIfNullish, s.function);
            uint32_t argument = temp();
            emit2(JsOp_Move, argument, s.key);
            emitOp(JsOp_Call);
            emit(result);
            emit(s.function);
            emit(constructor);
            emit(argument);
            emit(1);
            uint32_t done = jump(JsOp_Jump);
            land(skip);
            emit1(JsOp_LoadUndefined, result);
            land(done);
            emit3(JsOp_DefineOwnField, constructor, s.key, result);
        }
        statics.reset();
        emit2(JsOp_Move, dst, constructor);
        leaveScope(block);
    }

    // Compiles the function at `index`, and emits the closure that makes it into `dst`. Gives a function's code its
    // source text, which the node spans in the tree's source.
    void setSourceText(JsCode* code, const JsNode& node) {
        if (text == nullptr)
            text = jsStringFromText(heap, tree->source);
        code->text = text;
        code->textStart = node.sourceStart;
        code->textEnd = node.sourceEnd;
    }

    void compileFunction(uint32_t index, uint32_t dst) {
        emit2(JsOp_Closure, dst, compileFunctionCode(index));
        emitKeyName(index, dst);
    }

    // Compiles the function at `index` into its own code, and returns its index among the current code's functions.
    uint32_t compileFunctionCode(uint32_t index) {
        const JsNode& node = at(index);
        uint32_t scope = scopeOfNode.data[index];
        FunctionState* outer = f;
        FunctionState state = {};
        state.completion = kJsNone;
        state.strict = (node.flags & JsNodeFlag_Strict) != 0 || outer->strict;
        state.line = node.line;
        JsCode* code = static_cast<JsCode*>(jsAllocate(heap, JsCellKind_Code, sizeof(JsCode)));
        code->source = source;
        setSourceText(code, node);
        state.code = code;
        state.scope = scope;
        code->name = node.name;
        if (uint32_t inferred = inferredName(index); inferred != kJsNone)
            code->name = inferred;
        uint32_t params = node.listCount;
        if ((node.flags & JsNodeFlag_Rest) != 0)
            --params;
        // `length` counts the parameters before the first with a default.
        code->paramCount = isFieldInitializer(node) ? 1 : node.listCount;
        uint32_t length = 0;
        while (length < params && at(item(node, length)).kind != JsNodeKind_Default)
            ++length;
        code->flags = state.strict ? JsCodeFlag_Strict : 0;
        if ((node.flags & JsNodeFlag_Arrow) != 0)
            code->flags |= JsCodeFlag_Arrow;
        if ((node.flags & JsNodeFlag_Method) != 0 && (node.flags & JsNodeFlag_ClassConstructor) == 0)
            code->flags |= JsCodeFlag_Method;
        if ((node.flags & JsNodeFlag_ClassConstructor) != 0)
            code->flags |= JsCodeFlag_ClassConstructor;
        if ((node.flags & JsNodeFlag_Derived) != 0)
            code->flags |= JsCodeFlag_Derived;
        if ((node.flags & JsNodeFlag_Generator) != 0)
            code->flags |= JsCodeFlag_Generator;
        if ((node.flags & JsNodeFlag_Async) != 0)
            code->flags |= JsCodeFlag_Async;
        state.derived = (node.flags & JsNodeFlag_Derived) != 0;
        state.nextRegister = kJsRegisterFirstParameter + code->paramCount;
        state.maxRegister = state.nextRegister;
        f = &state;

        // An async function's call begins its state, so that what its parameters throw rejects its promise. An async
        // generator's state is the generator, and what its parameters throw, its call throws.
        if ((node.flags & (JsNodeFlag_Async | JsNodeFlag_Generator)) == JsNodeFlag_Async)
            emitOp(JsOp_AsyncStart);
        // A sloppy function of simple parameters that reads its arguments maps each element to its parameter's binding,
        // which lives in the function's environment so that the arguments object reaches it.
        bool simple = (node.flags & JsNodeFlag_Rest) == 0;
        for (uint32_t i = 0; i < node.listCount && simple; ++i)
            simple = at(item(node, i)).kind == JsNodeKind_Identifier;
        uint32_t argumentsBinding = findBinding(scope, nameArguments);
        bool readsArguments = argumentsBinding != kJsNone && bindings.data[argumentsBinding].used &&
            bindings.data[argumentsBinding].kind == BindingKind_Arguments;
        bool mapped = readsArguments && simple && !state.strict && node.listCount != 0;
        for (uint32_t i = 0; i < node.listCount && mapped; ++i)
            bindings.data[findBinding(scope, at(item(node, i)).name)].captured = true;
        allocate(scope);
        for (uint32_t i = 0; i < node.listCount && mapped; ++i) {
            const Binding& b = bindings.data[findBinding(scope, at(item(node, i)).name)];
            code->mappedArguments.push(b.parameter == i ? b.location : kJsNone);
        }
        const Scope& s = scopes.data[scope];
        if (s.hasEnvironment)
            emit1(JsOp_PushEnv, s.environmentSize);
        code->environmentSize = s.environmentSize;
        // Captured parameters, this and the callee move to the environment.
        for (uint32_t i = 0; i < s.bindings.count; ++i) {
            const Binding& b = bindings.data[s.bindings.data[i]];
            if (!b.captured)
                continue;
            if (b.kind == BindingKind_Parameter && b.parameter != kJsNone)
                writeBinding(scope, s.bindings.data[i], kJsRegisterFirstParameter + b.parameter, true);
            else if (b.kind == BindingKind_This)
                writeBinding(scope, s.bindings.data[i], kJsRegisterThis, true);
            else if (b.kind == BindingKind_Callee || b.kind == BindingKind_FunctionObject)
                writeBinding(scope, s.bindings.data[i], kJsRegisterCallee, true);
            else if (b.kind == BindingKind_NewTarget)
                writeBinding(scope, s.bindings.data[i], kJsRegisterNewTarget, true);
            else if (b.kind == BindingKind_EvalVars)
                makeEvalVars(scope, s.bindings.data[i]);
        }
        if (simple)
            code->flags |= JsCodeFlag_SimpleParameters;
        if (readsArguments) {
            uint32_t t = temp();
            emit1(JsOp_Arguments, t);
            writeBinding(scope, argumentsBinding, t, true);
            code->flags |= JsCodeFlag_Arguments;
            f->nextRegister = t;
        }
        // Defaults, patterns and the rest parameter, in order.
        state.inParameters = true;
        for (uint32_t i = 0; i < node.listCount; ++i) {
            uint32_t param = item(node, i);
            bool rest = (node.flags & JsNodeFlag_Rest) != 0 && i + 1 == node.listCount;
            bool defaulted = at(param).kind == JsNodeKind_Default;
            uint32_t target = defaulted ? at(param).first : param;
            if (!rest && !defaulted && simpleParameter(param) != kJsNone)
                continue;
            state.formal = i;
            state.simpleFormal = simpleParameter(param) != kJsNone;
            uint32_t v = temp();
            if (rest)
                emit2(JsOp_Rest, v, i);
            else
                emit2(JsOp_Move, v, kJsRegisterFirstParameter + i);
            if (defaulted)
                applyDefault(scope, param, v);
            if (simpleParameter(param) != kJsNone)
                writeBinding(scope, findBinding(scope, at(target).name), v, true);
            else
                bindTarget(scope, target, v, PatternMode_Initialize);
            f->nextRegister = v;
        }
        state.inParameters = false;
        state.formal = kJsNone;
        // Vars start undefined; parameters that share their names keep their values.
        for (uint32_t i = 0; i < s.bindings.count; ++i) {
            const Binding& b = bindings.data[s.bindings.data[i]];
            if (b.kind == BindingKind_Var && b.captured) {
                uint32_t t = temp();
                emit1(JsOp_LoadUndefined, t);
                writeBinding(scope, s.bindings.data[i], t, true);
                f->nextRegister = t;
            }
        }
        initializeBindings(scope);
        uint32_t inner = scope;
        if ((node.flags & JsNodeFlag_Concise) == 0 && scopeOfNode.data[node.first] != kJsNone) {
            inner = scopeOfNode.data[node.first];
            enterBody(scope, inner);
        }
        // A generator's call ends here, with the generator, which runs the body when it resumes.
        if ((node.flags & JsNodeFlag_Generator) != 0)
            emitOp(JsOp_InitialYield);

        if ((node.flags & JsNodeFlag_Concise) != 0) {
            // A field's initializer takes the field's key, which names its anonymous function as NamedEvaluation does,
            // where no name of the key's text did.
            if (isFieldInitializer(node) && inferredName(node.first) == kJsNone)
                nameFunctionByKey(node.first, kJsRegisterFirstParameter, JsPropertyKind_Value);
            uint32_t v = value(scope, node.first, temp());
            emit1(JsOp_Return, v);
        } else {
            const JsNode& body = at(node.first);
            beginDisposal(inner);
            for (uint32_t i = 0; i < body.listCount; ++i)
                statement(inner, item(body, i));
            endDisposal(inner);
            uint32_t v = temp();
            emit1(JsOp_LoadUndefined, v);
            emitReturn(inner, v);
        }
        code->registerCount = state.maxRegister;
        finishCode(code, state.opcodes);
        state.opcodes.reset();
        state.reset();
        state.tries.reset();
        state.labels.reset();
        f = outer;
        code->length = length;

        uint32_t function = f->code->functions.count;
        f->code->functions.push(code);
        return function;
    }

    // Enters the body of a function whose parameters have expressions (ScopeKind_Body), as
    // FunctionDeclarationInstantiation (ecma262/#sec-functiondeclarationinstantiation) makes its var environment: a var
    // of a parameter's name starts with the parameter's value, and any other var undefined.
    void enterBody(uint32_t function, uint32_t body) {
        allocate(body);
        const Scope& s = scopes.data[body];
        if (s.hasEnvironment) {
            emit1(JsOp_PushEnv, s.environmentSize);
            Context context = {.kind = ContextKind_Environment, .finallyNode = kJsNone};
            f->contexts.push(context);
        }
        for (uint32_t i = 0; i < s.bindings.count; ++i) {
            uint32_t binding = s.bindings.data[i];
            const Binding& b = bindings.data[binding];
            if (b.kind == BindingKind_EvalVars) {
                makeEvalVars(body, binding);
                continue;
            }
            if (b.kind != BindingKind_Var)
                continue;
            uint32_t v = temp();
            uint32_t parameter = findBinding(function, b.name);
            bool parameterValue = parameter != kJsNone && (bindings.data[parameter].kind == BindingKind_Parameter ||
                (bindings.data[parameter].kind == BindingKind_Arguments && bindings.data[parameter].used));
            if (parameterValue)
                readBinding(body, parameter, v);
            else
                emit1(JsOp_LoadUndefined, v);
            writeBinding(body, binding, v, true);
            f->nextRegister = v;
        }
        initializeBindings(body);
    }

    // Compiles an eval's code (ecma262/#sec-performeval): an indirect eval's at the global level, or the code of
    // `caller`'s direct eval `siteIndex`, in the scopes around its call that the caller recorded (JsEvalSite). Its
    // lexical declarations are its own, as are its vars and functions in strict code. A sloppy eval's vars and
    // functions are its caller's var scope's (ecma262/#sec-evaldeclarationinstantiation): bindings it has, properties
    // of its function's eval vars, or properties of the global object that a delete removes.
    JsCode* compileEval(const JsCode* PR_NULLABLE caller, uint32_t siteIndex) {
        const JsNode& program = at(tree->root);
        bool inParameters = false;
        bool strict = (program.flags & JsNodeFlag_Strict) != 0;
        uint32_t outer = addScope(ScopeKind_Script, kJsNone, kJsNone);
        uint32_t varScope = kJsNone;
        if (caller != nullptr) {
            const JsEvalSite& site = caller->evalSites.data[siteIndex];
            for (uint32_t i = site.scopeCount; i-- > 0;) {
                outer = addRecordedScope(caller, caller->evalScopes.data[site.firstScope + i], outer, site.strict);
                if (i == site.varScope)
                    varScope = outer;
            }
            inParameters = site.inParameters;
            evalInArrow = site.inArrow;
        }
        uint32_t scope = addScope(ScopeKind_Eval, outer, tree->root);
        scopes.data[scope].strict = strict;
        scopes.data[scope].forwardsVars = !strict;
        scopes.data[scope].varTarget = varScope;
        for (uint32_t i = 0; i < program.listCount; ++i)
            declareIn(item(program, i), scope);
        if (!strict)
            checkEvalVars(scope, varScope, inParameters);
        hoistBlockFunctions(scope);
        if (!failed)
            resolveIn(tree->root, scope);
        if (failed)
            return nullptr;

        FunctionState state = {};
        JsCode* code = static_cast<JsCode*>(jsAllocate(heap, JsCellKind_Code, sizeof(JsCode)));
        code->source = source;
        code->name = kJsNone;
        code->flags = JsCodeFlag_Script | (strict ? JsCodeFlag_Strict : JsCodeFlags(0));
        state.strict = strict;
        state.code = code;
        state.scope = scope;
        state.nextRegister = kJsRegisterFirstParameter;
        state.maxRegister = state.nextRegister;
        state.line = 1;
        f = &state;
        state.completion = temp();
        emit1(JsOp_LoadUndefined, state.completion);
        allocate(scope);
        const Scope& s = scopes.data[scope];
        if (s.hasEnvironment) {
            emit1(JsOp_PushEnv, s.environmentSize);
            Context context = {.kind = ContextKind_Environment, .finallyNode = kJsNone};
            f->contexts.push(context);
        }
        // The global object's properties are all checked before any is made
        // (ecma262/#sec-evaldeclarationinstantiation).
        if (s.forwardsVars && varScope == kJsNone) {
            for (uint32_t i = 0; i < s.bindings.count; ++i) {
                const Binding& b = bindings.data[s.bindings.data[i]];
                if (b.kind == BindingKind_Var || b.kind == BindingKind_Function)
                    emit3(JsOp_DeclareGlobal, b.name, globalDeclaration(b), 0);
            }
            declareGlobalBlockFunctions(scope, JsGlobalDeclaration_EvalBlockFunction, 1);
        }
        for (uint32_t i = 0; i < s.bindings.count; ++i) {
            const Binding& b = bindings.data[s.bindings.data[i]];
            if (b.kind != BindingKind_Var && b.kind != BindingKind_Function)
                continue;
            if (s.forwardsVars) {
                declareEvalVar(scope, b, varScope);
            } else if (b.kind == BindingKind_Var && b.captured) {
                // A strict eval's vars start undefined in its environment.
                uint32_t t = temp();
                emit1(JsOp_LoadUndefined, t);
                writeBinding(scope, s.bindings.data[i], t, true);
                f->nextRegister = t;
            }
        }
        initializeBindings(scope);
        for (uint32_t i = 0; i < program.listCount; ++i)
            statement(scope, item(program, i));
        emit1(JsOp_Return, state.completion);
        code->registerCount = state.maxRegister;
        finishCode(code, state.opcodes);
        state.opcodes.reset();
        state.reset();
        state.tries.reset();
        state.labels.reset();
        f = nullptr;
        return code;
    }

    // A scope around a direct eval, as its caller recorded it, whose bindings keep the slots they have there.
    uint32_t addRecordedScope(const JsCode* caller, const JsEvalScope& record, uint32_t parent, bool strict) {
        ScopeKind kind = ScopeKind_Block;
        if (record.kind == JsEvalScopeKind_Function)
            kind = ScopeKind_Function;
        else if (record.kind == JsEvalScopeKind_With)
            kind = ScopeKind_With;
        else if (record.kind == JsEvalScopeKind_Module)
            kind = ScopeKind_Module;
        else if (record.kind == JsEvalScopeKind_Body)
            kind = ScopeKind_Body;
        uint32_t index = addScope(kind, parent, kJsNone);
        Scope& scope = scopes.data[index];
        scope.arrow = record.arrow;
        scope.method = record.method;
        scope.derived = record.derived;
        scope.field = record.field;
        scope.strict = strict;
        scope.recorded = true;
        scope.hasEnvironment = true;
        for (uint32_t i = 0; i < record.bindingCount; ++i) {
            const JsEvalBinding& recorded = caller->evalBindings.data[record.firstBinding + i];
            bool import = recorded.kind == BindingKind_Import;
            Binding binding = {};
            binding.name = recorded.name;
            binding.kind = BindingKind(recorded.kind);
            binding.scope = index;
            binding.captured = !import;
            binding.used = true;
            binding.location = import ? kJsNone : recorded.location;
            binding.parameter = kJsNone;
            binding.entry = import ? recorded.location : 0;
            binding.initializedBy = kJsNone;
            binding.referencedEarly = true;
            bindings.push(binding);
            addBinding(index, bindings.count - 1);
        }
        return index;
    }

    // A sloppy eval's var or function must not take the name of a lexical declaration between its code and its caller's
    // var scope, the function's own among them, but for a catch's parameter (ecma262/#sec-evaldeclarationinstantiation,
    // ecma262/#sec-variablestatements-in-catch-blocks). An eval in a function's parameters declares its vars outside
    // the environment of the parameters and the arguments object of a function that is no arrow
    // (ecma262/#sec-functiondeclarationinstantiation), so it must not take their names either. The global object's are
    // checked as the code declares them.
    void checkEvalVars(uint32_t scope, uint32_t varScope, bool inParameters) {
        const Scope& s = scopes.data[scope];
        for (uint32_t i = 0; i < s.bindings.count; ++i) {
            const Binding& b = bindings.data[s.bindings.data[i]];
            if (b.kind != BindingKind_Var && b.kind != BindingKind_Function)
                continue;
            if (inParameters && varScope != kJsNone) {
                uint32_t parameter = findBinding(varScope, b.name);
                bool named = parameter != kJsNone && bindings.data[parameter].kind == BindingKind_Parameter;
                if (named || (!scopes.data[varScope].arrow && b.name == nameArguments)) {
                    fail("an eval in a function's parameters declares the name of a parameter", at(tree->root).line);
                    return;
                }
            }
            for (uint32_t around = s.parent; around != kJsNone && scopes.data[around].kind != ScopeKind_Script;
                    around = scopes.data[around].parent) {
                if (scopes.data[around].kind == ScopeKind_With)
                    continue;
                uint32_t found = findBinding(around, b.name);
                bool conflicts = found != kJsNone && bindings.data[found].kind != BindingKind_Catch;
                if (around == varScope)
                    conflicts = found != kJsNone && isLexical(bindings.data[found]);
                if (conflicts) {
                    fail("an eval's var takes the name of a lexical declaration", at(tree->root).line);
                    return;
                }
                if (around == varScope)
                    break;
            }
        }
    }

    // Declares a sloppy eval's var or function in its caller's var scope: a binding that the scope has keeps the name,
    // and otherwise the function's eval vars or the global object gets a property of it.
    void declareEvalVar(uint32_t scope, const Binding& b, uint32_t varScope) {
        if (varScope == kJsNone) {
            emit3(JsOp_DeclareGlobal, b.name, globalDeclaration(b), 1);
            return;
        }
        // A var or a parameter of the name is the eval's var, and a function expression's own name is not.
        uint32_t existing = findBinding(varScope, b.name);
        if (existing != kJsNone && !isLexical(bindings.data[existing]) &&
                bindings.data[existing].kind != BindingKind_Callee)
            return;
        uint32_t object = temp();
        readBinding(scope, findBinding(varScope, nameEvalVars), object);
        uint32_t has = temp();
        emit3(JsOp_HasProperty, has, object, b.name);
        uint32_t skip = jump(JsOp_JumpIfTrue, has);
        uint32_t key = temp();
        uint32_t value = temp();
        emit2(JsOp_Load, key, nameConstant(b.name));
        emit1(JsOp_LoadUndefined, value);
        emitOp(JsOp_DefineField);
        emit(object);
        emit(key);
        emit(value);
        land(skip);
        f->nextRegister = object;
    }

    // Declares the global vars of the hoisted block functions of a script's or a global eval's code, whose names its
    // own vars and functions do not declare already.
    void declareGlobalBlockFunctions(uint32_t varScope, JsGlobalDeclaration kind, uint32_t define) {
        // A name declares once, at its first hoisted block function.
        JsHashTable declaredNames{};
        for (uint32_t i = scopes.data[varScope].blockFunctions; i != kJsNone; i = blockFunctions.data[i].next) {
            const BlockFunction& candidate = blockFunctions.data[i];
            if (!candidate.hoisted)
                continue;
            uint32_t found = findBinding(varScope, candidate.name);
            bool declared = found != kJsNone && (bindings.data[found].kind == BindingKind_Var ||
                bindings.data[found].kind == BindingKind_Function);
            bool repeated = declaredNames.find(candidate.name) != kArrayMissing;
            declaredNames.findOrInsert(candidate.name, 0);
            if (!declared && !repeated)
                emit3(JsOp_DeclareGlobal, candidate.name, kind, define);
        }
        declaredNames.reset();
    }

    JsGlobalDeclaration globalDeclaration(const Binding& b) const {
        return b.kind == BindingKind_Function ? JsGlobalDeclaration_EvalFunction : JsGlobalDeclaration_EvalVar;
    }

    JsCode* compileScript() {
        uint32_t script = scopeOfNode.data[tree->root];
        FunctionState state = {};
        JsCode* code = static_cast<JsCode*>(jsAllocate(heap, JsCellKind_Code, sizeof(JsCode)));
        code->source = source;
        code->name = kJsNone;
        code->flags = JsCodeFlag_Script;
        const JsNode& program = at(tree->root);
        state.strict = (program.flags & JsNodeFlag_Strict) != 0;
        if (state.strict)
            code->flags |= JsCodeFlag_Strict;
        state.code = code;
        state.scope = script;
        state.nextRegister = kJsRegisterFirstParameter;
        state.maxRegister = state.nextRegister;
        state.line = 1;
        f = &state;
        state.completion = temp();
        emit1(JsOp_LoadUndefined, state.completion);
        // The script's vars are properties of the global object, and its lexical declarations the realm's, which are
        // all checked before any is made (ecma262/#sec-globaldeclarationinstantiation).
        const Scope& s = scopes.data[script];
        for (uint32_t define = 0; define < 2; ++define) {
            for (uint32_t i = 0; i < s.bindings.count; ++i) {
                const Binding& b = bindings.data[s.bindings.data[i]];
                if (b.kind == BindingKind_Var)
                    emit3(JsOp_DeclareGlobal, b.name, JsGlobalDeclaration_Var, define);
                else if (b.kind == BindingKind_Function)
                    emit3(JsOp_DeclareGlobal, b.name, JsGlobalDeclaration_Function, define);
                else if (isLexical(b))
                    emit3(JsOp_DeclareGlobal, b.name,
                        b.kind == BindingKind_Let ? JsGlobalDeclaration_Let : JsGlobalDeclaration_Const, define);
            }
            declareGlobalBlockFunctions(script, JsGlobalDeclaration_BlockFunction, define);
        }
        hoistFunctions(script);
        for (uint32_t i = 0; i < program.listCount; ++i)
            statement(script, item(program, i));
        emit1(JsOp_Return, state.completion);
        code->registerCount = state.maxRegister;
        finishCode(code, state.opcodes);
        state.opcodes.reset();
        state.reset();
        state.tries.reset();
        state.labels.reset();
        f = nullptr;
        return code;
    }

    // A module's body (ecma262/#sec-source-text-module-record-initialize-environment): its environment, with its
    // functions and the holes of its lexical bindings, then a suspension until it evaluates, and then its statements.
    JsCode* compileModule() {
        uint32_t module = scopeOfNode.data[tree->root];
        const JsNode& program = at(tree->root);
        FunctionState state = {};
        JsCode* code = static_cast<JsCode*>(jsAllocate(heap, JsCellKind_Code, sizeof(JsCode)));
        code->source = source;
        code->name = kJsNone;
        code->flags = JsCodeFlag_Strict | JsCodeFlag_Generator | JsCodeFlag_Module;
        if ((program.flags & JsNodeFlag_Async) != 0)
            code->flags |= JsCodeFlag_Async;
        state.strict = true;
        state.code = code;
        state.scope = module;
        state.completion = kJsNone;
        state.nextRegister = kJsRegisterFirstParameter;
        state.maxRegister = state.nextRegister;
        state.line = 1;
        f = &state;
        allocate(module);
        const Scope& s = scopes.data[module];
        if (s.hasEnvironment)
            emit1(JsOp_PushEnv, s.environmentSize);
        code->environmentSize = s.environmentSize;
        initializeBindings(module);
        emitOp(JsOp_InitialYield);
        beginDisposal(module);
        for (uint32_t i = 0; i < program.listCount; ++i)
            statement(module, item(program, i));
        endDisposal(module);
        uint32_t v = temp();
        emit1(JsOp_LoadUndefined, v);
        emit1(JsOp_Return, v);
        code->registerCount = state.maxRegister;
        finishCode(code, state.opcodes);
        state.opcodes.reset();
        state.reset();
        state.tries.reset();
        state.labels.reset();
        f = nullptr;
        exports(module);
        return code;
    }

    // The module's export entries (ecma262/#sec-parsemodule), once its bindings have their slots. An export of an
    // import's name is an indirect export of what the import names.
    void exports(uint32_t module) {
        const JsNode& program = at(tree->root);
        for (uint32_t i = 0; i < program.listCount && !failed; ++i) {
            const JsNode& node = at(item(program, i));
            if (node.kind != JsNodeKind_Export)
                continue;
            if ((node.flags & JsNodeFlag_Star) != 0) {
                moduleInfo->starExports.push({kJsNone, kJsNone, node.op, kJsNone});
                continue;
            }
            if (node.first != kJsNone) {
                RawArray<uint32_t> names{};
                const JsNode& exported = at(node.first);
                if ((node.flags & JsNodeFlag_Default) != 0) {
                    bool named = (exported.kind == JsNodeKind_FunctionDecl || exported.kind == JsNodeKind_ClassDecl) &&
                        at(exported.first).name != kJsNone;
                    uint32_t local = named ? at(exported.first).name : nameDefaultBinding;
                    const Binding& b = bindings.data[findBinding(module, local)];
                    moduleInfo->localExports.push({nameDefaultExport, b.location, kJsNone, kJsNone});
                } else if (exported.kind == JsNodeKind_Var) {
                    for (uint32_t d = 0; d < exported.listCount; ++d)
                        jsBoundNames(tree, at(item(exported, d)).first, &names);
                } else {
                    names.push(at(exported.first).name);
                }
                for (uint32_t n = 0; n < names.count; ++n) {
                    const Binding& b = bindings.data[findBinding(module, names.data[n])];
                    moduleInfo->localExports.push({names.data[n], b.location, kJsNone, kJsNone});
                }
                names.reset();
                continue;
            }
            for (uint32_t s = 0; s < node.listCount; ++s) {
                const JsNode& specifier = at(item(node, s));
                if ((node.flags & JsNodeFlag_From) != 0) {
                    uint32_t imported = (specifier.flags & JsNodeFlag_Star) != 0 ? kJsNone : specifier.name;
                    moduleInfo->indirectExports.push({specifier.string, kJsNone, node.op, imported});
                    continue;
                }
                uint32_t found = findBinding(module, specifier.name);
                if (found == kJsNone) {
                    fail("an export names no binding of the module", specifier.line);
                    break;
                }
                const Binding& b = bindings.data[found];
                if (b.kind == BindingKind_Import) {
                    const JsModuleImportEntry& entry = moduleInfo->imports.data[b.entry];
                    moduleInfo->indirectExports.push({specifier.string, kJsNone, entry.request, entry.name});
                } else {
                    moduleInfo->localExports.push({specifier.string, b.location, kJsNone, kJsNone});
                }
            }
        }
    }

    // Names the pseudo-bindings, and gives each node no scope yet.
    void prepare(JsModuleInfo* info) {
        moduleInfo = info;
        nameThis = jsNameFromText(heap, "this");
        nameArguments = jsNameFromText(heap, "arguments");
        nameWith = jsNameFromText(heap, "%with");
        nameNewTarget = jsNameFromText(heap, "%newTarget");
        nameFunctionObject = jsNameFromText(heap, "%function");
        nameLength = jsNameFromText(heap, "length");
        nameDefaultBinding = jsNameFromText(heap, "*default*");
        nameDefaultExport = jsNameFromText(heap, "default");
        nameEvalVars = jsNameFromText(heap, "%evalVars");
        scopeOfNode.resize(tree->nodes.count);
        for (uint32_t i = 0; i < tree->nodes.count; ++i)
            scopeOfNode.data[i] = kJsNone;
    }

    void reset() {
        for (uint32_t i = 0; i < scopes.count; ++i) {
            scopes.data[i].bindings.reset();
            scopes.data[i].names.reset();
            scopes.data[i].hoisted.reset();
        }
        scopes.reset();
        bindings.reset();
        scopeOfNode.reset();
        chainLinks.reset();
        blockFunctions.reset();
        blockFunctionOf.reset();
        inferredNames.reset();
        keyNames.reset();
        labelPool.reset();
        finallyScopes.reset();
    }
};

} // namespace

uint32_t jsJumpField(JsOp op) {
    switch (op) {
        case JsOp_Jump:
            return 0;
        case JsOp_JumpIfTrue:
        case JsOp_JumpIfFalse:
        case JsOp_JumpIfNullish:
            return 1;
        case JsOp_ForInNext:
        case JsOp_IteratorStep:
        case JsOp_JumpUnlessStrictEq:
        case JsOp_JumpUnlessStrictNe:
        case JsOp_JumpUnlessLt:
        case JsOp_JumpUnlessLe:
        case JsOp_JumpUnlessGt:
        case JsOp_JumpUnlessGe:
        case JsOp_JumpIfStrictEq:
        case JsOp_JumpIfStrictNe:
        case JsOp_JumpIfLt:
        case JsOp_JumpIfLe:
        case JsOp_JumpIfGt:
        case JsOp_JumpIfGe:
            return 2;
        case JsOp_DelegateStep:
            return 3;
        default:
            return kJsNone;
    }
}

void jsModuleInfoReset(JsModuleInfo* info) {
    info->imports.reset();
    info->localExports.reset();
    info->indirectExports.reset();
    info->starExports.reset();
}

JsCode* PR_NULLABLE jsCompileModule(JsRealm* realm, const JsTree* tree, JsString* PR_NULLABLE source, JsModuleInfo* info,
        JsSourceError* error) {
    JsHeap* heap = realm->heap;
    Compiler compiler = {.heap = heap, .realm = realm, .tree = tree, .error = error, .source = source};
    jsStackMark(compiler.heap);
    compiler.prepare(info);
    compiler.declareIn(tree->root, kJsNone);
    uint32_t module = compiler.scopeOfNode.data[tree->root];
    if (!compiler.failed)
        compiler.resolveIn(tree->root, module);
    JsCode* code = compiler.failed ? nullptr : compiler.compileModule();
    if (compiler.failed)
        code = nullptr;
    compiler.reset();
    return code;
}

JsCode* PR_NULLABLE jsCompile(JsRealm* realm, const JsTree* tree, JsString* PR_NULLABLE source, JsSourceError* error) {
    JsHeap* heap = realm->heap;
    Compiler compiler = {.heap = heap, .realm = realm, .tree = tree, .error = error, .source = source};
    jsStackMark(compiler.heap);
    JsModuleInfo none = {};
    compiler.prepare(&none);
    compiler.declareIn(tree->root, kJsNone);
    uint32_t script = compiler.scopeOfNode.data[tree->root];
    if (!compiler.failed)
        compiler.resolveIn(tree->root, script);
    JsCode* code = compiler.failed ? nullptr : compiler.compileScript();
    if (compiler.failed)
        code = nullptr;
    compiler.reset();
    return code;
}

JsCode* PR_NULLABLE jsCompileEval(JsRealm* realm, const JsTree* tree, JsString* PR_NULLABLE source,
        const JsCode* PR_NULLABLE caller, uint32_t site, JsSourceError* error) {
    Compiler compiler = {.heap = realm->heap, .realm = realm, .tree = tree, .error = error, .source = source};
    jsStackMark(compiler.heap);
    JsModuleInfo none = {};
    compiler.prepare(&none);
    JsCode* code = compiler.compileEval(caller, site);
    if (compiler.failed)
        code = nullptr;
    compiler.reset();
    return code;
}

} // namespace pr_impl
