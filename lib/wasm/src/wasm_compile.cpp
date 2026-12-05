// Function bodies: validated as the specification's algorithm does, over a stack of operand types and a stack of
// labels, and compiled in the same pass. The height of the operand stack is known at every instruction, so each operand
// is a slot of the frame, past the locals, and an instruction names its operands' slots instead of moving a stack
// pointer.

#include "wasm/src/wasm_compile.h"

#include "pr/assert.h"

#include "wasm/src/wasm_simd_table.h"

namespace pr_impl {

namespace {

// The type of an operand that unreachable code popped from an empty stack, which matches any type.
constexpr PrWasmValueType kUnknown = PrWasmValueType_None;

// The types that a block takes and leaves: a function type's, or a single result, which the block type holds.
struct BlockType {
    const PrWasmValueType* PR_NULLABLE params;
    uint32_t paramCount;
    const PrWasmValueType* PR_NULLABLE results;     // null for a single result
    uint32_t resultCount;
    PrWasmValueType single;

    const PrWasmValueType* PR_NULLABLE resultTypes() const {
        return results != nullptr || resultCount == 0 ? results : &single;
    }
};

// The structured instruction that a label belongs to.
enum {
    LabelKind_Function,
    LabelKind_Block,
    LabelKind_Loop,
    LabelKind_If,
    LabelKind_Else,
    LabelKind_TryTable,
    LabelKind_Try,              // a legacy try, before its catches
    LabelKind_Catch,            // a legacy try's catch
    LabelKind_CatchAll,         // a legacy try's catch_all, which is its last
};
typedef uint8_t LabelKind;

// A structured instruction whose end has not been reached.
struct Label {
    LabelKind kind;
    bool unreachable;           // the rest of the block is unreachable, after a branch or a trap
    bool dead;                  // the block began in unreachable code, so none of it is compiled
    BlockType type;
    uint32_t height;            // the operand stack's height below the block's parameters
    uint32_t base;              // where a branch to the label puts its values: the height, but in a legacy catch, which
                                // keeps the exception below its operands
    uint32_t range;             // the handler of a try_table or a legacy try (WasmCatchRange), or kWasmNone
    uint32_t start;             // the loop's first instruction
    uint32_t fixups;            // the first branch to the label's end, or kWasmNone
    uint32_t elseBranch;        // an if's branch to its else, or kWasmNone
    uint32_t initsHeight;       // the locals that the block found initialized: inits below this height
};

// A forward branch whose distance is set when its label ends.
struct Fixup {
    uint32_t op;
    uint32_t next;
};

// The signature of a numeric instruction: its operands' types, the second None for one operand, and its result's.
struct NumericType {
    PrWasmValueType first;
    PrWasmValueType second;
    PrWasmValueType result;
};

// The slots that a value takes in a frame: two for a v128, and one for any other.
uint32_t slotsOf(PrWasmValueType type) {
    return type == PrWasmValueType_V128 ? 2 : 1;
}

uint32_t slotsOf(const PrWasmValueType* PR_NULLABLE types, uint32_t count) {
    uint32_t slots = 0;
    for (uint32_t i = 0; i < count; ++i)
        slots += slotsOf(types[i]);
    return slots;
}

// The immediate form of each binary numeric instruction that has one (WasmOpcode), by its code in the binary format.
struct ImmediateForm {
    uint8_t code;
    WasmOpcode opcode;
};

constexpr ImmediateForm kImmediateForms[] = {
    {0x46, WasmOpcode_I32EqImm},
    {0x47, WasmOpcode_I32NeImm},
    {0x48, WasmOpcode_I32LtSImm},
    {0x49, WasmOpcode_I32LtUImm},
    {0x4a, WasmOpcode_I32GtSImm},
    {0x4b, WasmOpcode_I32GtUImm},
    {0x4c, WasmOpcode_I32LeSImm},
    {0x4d, WasmOpcode_I32LeUImm},
    {0x4e, WasmOpcode_I32GeSImm},
    {0x4f, WasmOpcode_I32GeUImm},
    {0x51, WasmOpcode_I64EqImm},
    {0x52, WasmOpcode_I64NeImm},
    {0x53, WasmOpcode_I64LtSImm},
    {0x54, WasmOpcode_I64LtUImm},
    {0x55, WasmOpcode_I64GtSImm},
    {0x56, WasmOpcode_I64GtUImm},
    {0x57, WasmOpcode_I64LeSImm},
    {0x58, WasmOpcode_I64LeUImm},
    {0x59, WasmOpcode_I64GeSImm},
    {0x5a, WasmOpcode_I64GeUImm},
    {0x5b, WasmOpcode_F32EqImm},
    {0x5c, WasmOpcode_F32NeImm},
    {0x5d, WasmOpcode_F32LtImm},
    {0x5e, WasmOpcode_F32GtImm},
    {0x5f, WasmOpcode_F32LeImm},
    {0x60, WasmOpcode_F32GeImm},
    {0x61, WasmOpcode_F64EqImm},
    {0x62, WasmOpcode_F64NeImm},
    {0x63, WasmOpcode_F64LtImm},
    {0x64, WasmOpcode_F64GtImm},
    {0x65, WasmOpcode_F64LeImm},
    {0x66, WasmOpcode_F64GeImm},
    {0x6a, WasmOpcode_I32AddImm},
    {0x6b, WasmOpcode_I32SubImm},
    {0x6c, WasmOpcode_I32MulImm},
    {0x71, WasmOpcode_I32AndImm},
    {0x72, WasmOpcode_I32OrImm},
    {0x73, WasmOpcode_I32XorImm},
    {0x74, WasmOpcode_I32ShlImm},
    {0x75, WasmOpcode_I32ShrSImm},
    {0x76, WasmOpcode_I32ShrUImm},
    {0x77, WasmOpcode_I32RotlImm},
    {0x78, WasmOpcode_I32RotrImm},
    {0x7c, WasmOpcode_I64AddImm},
    {0x7d, WasmOpcode_I64SubImm},
    {0x7e, WasmOpcode_I64MulImm},
    {0x83, WasmOpcode_I64AndImm},
    {0x84, WasmOpcode_I64OrImm},
    {0x85, WasmOpcode_I64XorImm},
    {0x86, WasmOpcode_I64ShlImm},
    {0x87, WasmOpcode_I64ShrSImm},
    {0x88, WasmOpcode_I64ShrUImm},
    {0x89, WasmOpcode_I64RotlImm},
    {0x8a, WasmOpcode_I64RotrImm},
    {0x92, WasmOpcode_F32AddImm},
    {0x93, WasmOpcode_F32SubImm},
    {0x94, WasmOpcode_F32MulImm},
    {0x95, WasmOpcode_F32DivImm},
    {0x96, WasmOpcode_F32MinImm},
    {0x97, WasmOpcode_F32MaxImm},
    {0x98, WasmOpcode_F32CopysignImm},
    {0xa0, WasmOpcode_F64AddImm},
    {0xa1, WasmOpcode_F64SubImm},
    {0xa2, WasmOpcode_F64MulImm},
    {0xa3, WasmOpcode_F64DivImm},
    {0xa4, WasmOpcode_F64MinImm},
    {0xa5, WasmOpcode_F64MaxImm},
    {0xa6, WasmOpcode_F64CopysignImm},
};

// The immediate form of the numeric instruction of binary code `code`, or WasmOpcode_Count for one without.
WasmOpcode immediateForm(uint8_t code) {
    for (const ImmediateForm& form : kImmediateForms) {
        if (form.code == code)
            return form.opcode;
    }
    return WasmOpcode_Count;
}

// Where an operand's value is (Compiler::sources): a slot, or kConstantSource for a constant that the compiler holds.
constexpr uint32_t kConstantSource = 0xffffffffu;

// The state of compiling one function. A local or an operand is a slot of the frame, or two for a v128: the locals'
// first, in order, and then the operands'.
struct Compiler {
    WasmModule* module;
    WasmReader* reader;
    const RawArray<uint8_t>* refs;
    bool hasDataCount;
    uint32_t dataCount;
    RawArray<PrWasmValueType> locals;
    RawArray<uint32_t> localSlots;  // by local: its first slot
    RawArray<uint8_t> initialized;  // by local: 1 if it holds a value, which a local without a default needs to be read
    RawArray<uint32_t> inits;       // the locals without a default that a block set, which its end forgets
    RawArray<PrWasmValueType> stack;
    RawArray<uint32_t> slots;       // by operand: its first slot, which it is written to

    // By operand, where its value is read from: its slot, the slot of the local that local.get read while the local is
    // unchanged, or kConstantSource for a constant, whose value is in `constants`. An operand is copied into its slot
    // only where the code needs it there: at a branch, at a block's start or end, as a call's argument, before its
    // local changes, and for any instruction that reads its operands from consecutive slots.
    RawArray<uint32_t> sources;
    RawArray<uint64_t> constants;

    // The i32 comparison, or eqz, that was the last instruction emitted, whose result is the top operand, which a br_if
    // or an if that takes it fuses with (fusedOp), or kWasmNone.
    uint32_t compareOp;
    uint32_t compareIndex;          // in the comparisons from i32.eq, or 10 for i32.eqz
    bool compareImmediate;

    // The instruction that was the last emitted, whose destination (its a) is the top operand's slot, which a local.set
    // or local.tee of the operand writes to the local instead of copying it (storeResult), or kWasmNone.
    uint32_t resultOp;
    RawArray<Label> labels;
    RawArray<Fixup> fixups;
    RawArray<WasmCatchClause> legacyClauses; // the clauses of the legacy trys that have not ended, and their handlers
    RawArray<uint32_t> legacyRanges;
    RawArray<uint32_t> safepointScratch; // the traced slots of the safepoint being recorded
    uint32_t localCount;                 // the locals' slots
    uint32_t top;                        // the first slot past the operands
    uint32_t maxTop;
    uint32_t codeIndex;             // the function's code record

    bool fail(const char* message, PrStatus status = PrStatus_InvalidData) { return reader->fail(message, status); }
    bool failed() const { return reader->failed(); }

    // The first slot of the operand at `height`, or past the operands for the height of the stack.
    uint32_t slot(uint32_t height) const { return height < stack.count ? slots.data[height] : top; }
    uint32_t height() const { return stack.count; }

    // The slots of the `count` operands at the top of the stack.
    uint32_t slotsAbove(uint32_t count) const { return top - slot(height() - count); }

    // Drops the operands above `height`.
    void truncate(uint32_t height) {
        if (height < stack.count) {
            top = slots.data[height];
            stack.count = height;
            slots.count = height;
            sources.count = height;
            constants.count = height;
        }
        compareOp = kWasmNone;
        resultOp = kWasmNone;
    }

    // Copies the operand at `height` into its slot, if it is not there.
    void materialize(uint32_t height) {
        uint32_t source = sources.data[height];
        uint32_t home = slots.data[height];
        if (source == home)
            return;
        if (source == kConstantSource)
            emitImmediate(WasmOpcode_Const, home, 0, constants.data[height]);
        else
            emit(stack.data[height] == PrWasmValueType_V128 ? WasmOpcode_Copy128 : WasmOpcode_Copy, home, source);
        sources.data[height] = home;
    }

    // Copies each operand from `height` up into its slot.
    void materializeFrom(uint32_t height) {
        for (uint32_t i = height; i < stack.count; ++i)
            materialize(i);
    }

    // Returns true if each operand from `height` up is in its slot.
    bool inSlots(uint32_t height) const {
        for (uint32_t i = height; i < stack.count; ++i) {
            if (sources.data[i] != slots.data[i])
                return false;
        }
        return true;
    }

    // Copies each operand that reads the local of slot `local` into its slot, before the local changes.
    void materializeLocal(uint32_t local) {
        for (uint32_t i = 0; i < stack.count; ++i) {
            if (sources.data[i] == local)
                materialize(i);
        }
    }

    // Where the operand at `height` is read from: its slot or its local's, after a constant is written to its slot.
    uint32_t source(uint32_t height) {
        if (height >= stack.count)
            return top;
        if (sources.data[height] == kConstantSource)
            materialize(height);
        return sources.data[height];
    }

    // Returns true if the operand at `height` is a constant, and writes it.
    bool constantAt(uint32_t height, uint64_t* value) const {
        if (height >= stack.count || sources.data[height] != kConstantSource)
            return false;
        *value = constants.data[height];
        return true;
    }

    // Pushes an operand of `type` whose value is a local's, or a constant.
    void pushLocal(PrWasmValueType type, uint32_t local) {
        push(type);
        sources.last() = local;
    }
    void pushConstant(PrWasmValueType type, uint64_t value) {
        push(type);
        sources.last() = kConstantSource;
        constants.last() = value;
    }

    bool emitting() const {
        const Label& label = labels.last();
        return !label.unreachable && !label.dead;
    }

    // Records the instruction about to be emitted as a safepoint, whose frame holds the operands below `live`, which
    // are on the stack. An operand that reads a local is the local's, which every safepoint of the function has. As the
    // stack grows and shrinks, the lists of one function's safepoints begin alike, so a list that begins the last
    // one's, or that extends the last one's, shares its slots, and a deep stack across many calls takes its slots once.
    void safepoint(uint32_t live) {
        if (!emitting())
            return;
        PR_ASSERT(live <= height());
        RawArray<uint32_t>& traced = safepointScratch;
        traced.clear();
        for (uint32_t i = 0; i < live; ++i) {
            WasmTrace trace = wasmValueTypeTrace(module->engine, stack.data[i]);
            if (sources.data[i] == slots.data[i] && trace != WasmTrace_None)
                traced.push(slot(i) | (trace == WasmTrace_Func ? kWasmFuncSlot : 0));
        }
        RawArray<uint32_t>& all = module->safepointSlots;
        uint32_t first = all.count;
        if (module->safepoints.count != 0 && module->safepoints.last().code == codeIndex) {
            const WasmSafepoint& last = module->safepoints.last();
            uint32_t shared = 0;
            while (shared < last.count && shared < traced.count && all.data[last.first + shared] == traced.data[shared])
                ++shared;
            // A list that begins the last one's is the start of it, and one that extends the last one, whose slots end
            // the array, continues it.
            if (shared == traced.count || (shared == last.count && last.first + last.count == all.count)) {
                first = last.first;
                for (uint32_t i = shared; i < traced.count; ++i)
                    all.push(traced.data[i]);
            }
        }
        if (first == all.count)
            all.append(traced.data, traced.count);
        module->safepoints.push({.op = module->code.count, .code = codeIndex, .first = first, .count = traced.count});
    }

    // Appends an instruction if the code is reachable, and returns its index.
    uint32_t emit(WasmOpcode opcode, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0, uint32_t d = 0) {
        compareOp = kWasmNone;
        resultOp = kWasmNone;
        uint32_t index = module->code.count;
        if (emitting())
            module->code.push({wasmHandlers[opcode], a, b, c, d});
        return index;
    }

    uint32_t emitImmediate(WasmOpcode opcode, uint32_t a, uint32_t b, uint64_t immediate) {
        return emit(opcode, a, b, uint32_t(immediate), uint32_t(immediate >> 32));
    }

    void push(PrWasmValueType type) {
        compareOp = kWasmNone;
        resultOp = kWasmNone;
        stack.push(type);
        slots.push(top);
        sources.push(top);
        constants.push(0);
        top += slotsOf(type);
        if (top > maxTop)
            maxTop = top;
    }

    PrWasmValueType pop() {
        const Label& label = labels.last();
        if (stack.count == label.height) {
            if (!label.unreachable)
                fail("type mismatch");
            return kUnknown;
        }
        truncate(stack.count - 1);
        return stack.data[stack.count];
    }

    // Returns true if `type` matches `expected`, either of which may be kUnknown, which matches any type.
    bool matches(PrWasmValueType type, PrWasmValueType expected) const {
        return type == kUnknown || expected == kUnknown || wasmValueTypeMatches(module->engine, type, expected);
    }

    // Pops an operand that matches `expected`, and returns its type, which is kUnknown in unreachable code.
    PrWasmValueType pop(PrWasmValueType expected) {
        PrWasmValueType type = pop();
        if (!matches(type, expected))
            fail("type mismatch");
        return type;
    }

    // Forgets the locals that the innermost block set, which are uninitialized again after it (wasm-core-2/#locals).
    void resetInits(uint32_t height) {
        while (inits.count > height)
            initialized.data[inits.data[--inits.count]] = 0;
    }

    void popTypes(const PrWasmValueType* PR_NULLABLE types, uint32_t count) {
        for (uint32_t i = count; i-- > 0;)
            pop(types[i]);
    }

    void pushTypes(const PrWasmValueType* PR_NULLABLE types, uint32_t count) {
        for (uint32_t i = 0; i < count; ++i)
            push(types[i]);
    }

    void setUnreachable() {
        Label& label = labels.last();
        truncate(label.height);
        label.unreachable = true;
    }

    // The types that a branch to `label` carries: a loop's parameters, or another block's results.
    void labelTypes(const Label& label, const PrWasmValueType* PR_NULLABLE* types, uint32_t* count) const {
        if (label.kind == LabelKind_Loop) {
            *types = label.type.params;
            *count = label.type.paramCount;
        } else {
            *types = label.type.resultTypes();
            *count = label.type.resultCount;
        }
    }

    // Returns the label that the relative depth `depth` names, or null after failing.
    Label* PR_NULLABLE label(uint32_t depth) {
        if (depth >= labels.count) {
            fail("unknown label");
            return nullptr;
        }
        return &labels.data[labels.count - 1 - depth];
    }

    // Sets the branch `op`, or the branch target that follows a br_table, to reach `label`: now for a loop, and when
    // the label ends for another block.
    void target(uint32_t op, uint32_t labelIndex) {
        if (!emitting())
            return;
        Label& to = labels.data[labelIndex];
        if (to.kind == LabelKind_Loop) {
            module->code.data[op].a = uint32_t(int32_t(to.start) - int32_t(op));
        } else {
            fixups.push({op, to.fixups});
            to.fixups = fixups.count - 1;
        }
    }

    // Points the branches of `label` at `to`.
    void patch(const Label& label, uint32_t to) {
        for (uint32_t at = label.fixups; at != kWasmNone; at = fixups.data[at].next) {
            uint32_t op = fixups.data[at].op;
            module->code.data[op].a = uint32_t(int32_t(to) - int32_t(op));
        }
    }

    bool readBlockType(BlockType* type) {
        *type = {};
        int64_t code = reader->varS33();
        if (failed())
            return false;
        if (code == -64)
            return true;
        if (code < 0) {
            // A single value type, whose code is the low seven bits, which a reference type's heap type follows.
            uint8_t value = uint8_t(code & 0x7f);
            PrWasmValueType single = PrWasmValueType_None;
            if (value >= PrWasmValueType_F64 && value <= PrWasmValueType_I32) {
                single = value;
            } else if (value == PrWasmValueType_NullableRef || value == PrWasmValueType_Ref) {
                PrWasmHeapType heap = wasmReadHeapType(reader, module);
                if (failed())
                    return false;
                single = prWasmRefType(heap, value == PrWasmValueType_NullableRef);
            } else if (value >= PrWasmHeapType_Exn && value <= PrWasmHeapType_NoExn) {
                single = prWasmRefType(value, true);
            } else if (value == PrWasmValueType_V128) {
                single = PrWasmValueType_V128;
            } else {
                return fail("malformed value type");
            }
            type->single = single;
            type->resultCount = 1;
            return true;
        }
        if (uint64_t(code) >= module->types.count)
            return fail("unknown type");
        const WasmTypeDef* def = wasmModuleType(module, uint32_t(code));
        if (def->kind != WasmTypeKind_Func)
            return fail("type mismatch");
        const PrWasmFuncType& function = def->function;
        type->params = function.types;
        type->paramCount = function.paramCount;
        type->results = function.types + function.paramCount;
        type->resultCount = function.resultCount;
        return true;
    }

    // Begins a block of `kind` whose parameters are on the stack.
    void beginBlock(LabelKind kind, const BlockType& type) {
        popTypes(type.params, type.paramCount);
        const Label& outer = labels.last();
        Label label = {
            .kind = kind,
            .dead = outer.dead || outer.unreachable,
            .type = type,
            .height = stack.count,
            .base = stack.count,
            .range = kWasmNone,
            .start = module->code.count,
            .fixups = kWasmNone,
            .elseBranch = kWasmNone,
            .initsHeight = inits.count,
        };
        labels.push(label);
        compareOp = kWasmNone;
        resultOp = kWasmNone;
        pushTypes(type.params, type.paramCount);
    }

    // Checks that the stack holds exactly the label's results.
    void checkResults(const Label& label) {
        const PrWasmValueType* results = label.type.resultTypes();
        for (uint32_t i = label.type.resultCount; i-- > 0;)
            pop(results[i]);
        if (stack.count != label.height)
            fail("type mismatch");
    }

    // Branches to `label`, carrying the operands of `width` slots that start at `first`.
    void branch(uint32_t labelIndex, uint32_t first, uint32_t width) {
        const Label& to = labels.data[labelIndex];
        uint32_t destination = slot(to.base);
        uint32_t op = 0;
        if (width == 0 || destination == first)
            op = emit(WasmOpcode_Br);
        else
            op = emit(WasmOpcode_BrCopy, 0, first, destination, width);
        target(op, labelIndex);
    }

    bool readMemArg(uint32_t naturalAlignment, uint64_t* offset) {
        uint32_t alignment = reader->varU32();
        if (failed())
            return false;
        if ((alignment & 0x40) != 0) {
            alignment &= ~0x40u;
            if (reader->varU32() != 0 && !failed())
                return fail("multiple memories are not supported", PrStatus_NotSupported);
        }
        *offset = reader->varU32();
        if (failed())
            return false;
        if (module->memories.count == 0)
            return fail("unknown memory 0");
        if (alignment > naturalAlignment)
            return fail("alignment must not be larger than natural");
        return true;
    }

    bool readMemoryIndex() {
        uint32_t index = reader->varU32();
        if (failed())
            return false;
        if (index >= module->memories.count)
            return fail(index == 0 ? "unknown memory 0" : "unknown memory");
        return true;
    }

    bool readTableIndex(uint32_t* table) {
        *table = reader->varU32();
        if (failed())
            return false;
        if (*table >= module->tables.count)
            return fail("unknown table");
        return true;
    }

    void load(WasmOpcode opcode, uint32_t naturalAlignment, PrWasmValueType result) {
        uint64_t offset = 0;
        if (!readMemArg(naturalAlignment, &offset))
            return;
        uint32_t home = slot(height() - 1);
        uint32_t address = source(height() - 1);
        pop(PrWasmValueType_I32);
        push(result);
        noteResult(emitImmediate(opcode, home, address, offset));
    }

    void store(WasmOpcode opcode, uint32_t naturalAlignment, PrWasmValueType value) {
        uint64_t offset = 0;
        if (!readMemArg(naturalAlignment, &offset))
            return;
        uint32_t address = source(height() - 2);
        uint32_t stored = source(height() - 1);
        pop(value);
        pop(PrWasmValueType_I32);
        emitImmediate(opcode, address, stored, offset);
    }

    // Pops the operands of `type` and pushes its result, and emits `opcode` over them, with the result in the first
    // operand's slot: its immediate form `immediate`, if it has one, for a constant second operand. An i32 comparison
    // (`compare`, an index from i32.eq, or 10 for i32.eqz) is left for a branch to fuse with.
    void numeric(WasmOpcode opcode, NumericType type, WasmOpcode immediate, uint32_t compare) {
        if (type.second == PrWasmValueType_None) {
            uint32_t home = slot(height() - 1);
            uint32_t x = source(height() - 1);
            pop(type.first);
            push(type.result);
            uint32_t op = emit(opcode, home, x);
            noteResult(op);
            noteCompare(op, compare, false);
            return;
        }
        uint32_t home = slot(height() - 2);
        uint64_t constant = 0;
        bool immediateForm = immediate != WasmOpcode_Count && constantAt(height() - 1, &constant);
        uint32_t x = source(height() - 2);
        uint32_t y = immediateForm ? 0 : source(height() - 1);
        pop(type.second);
        pop(type.first);
        push(type.result);
        uint32_t op = immediateForm ? emitImmediate(immediate, home, x, constant) : emit(opcode, home, x, y);
        noteResult(op);
        noteCompare(op, compare, immediateForm);
    }

    // Notes an instruction just emitted as `op`, whose a is the top operand's slot, which it only writes.
    void noteResult(uint32_t op) {
        if (emitting())
            resultOp = op;
    }

    // Stores the top operand to the local of slot `local` by having the instruction that computed it write it there, if
    // it was the last emitted, and no other operand reads the local. Returns true if it did.
    bool storeResult(uint32_t local) {
        uint32_t value = height() - 1;
        if (resultOp == kWasmNone || resultOp != module->code.count - 1 || sources.data[value] != slots.data[value])
            return false;
        for (uint32_t i = 0; i < value; ++i) {
            if (sources.data[i] == local)
                return false;
        }
        module->code.data[resultOp].a = local;
        resultOp = kWasmNone;
        return true;
    }

    // Notes an i32 comparison just emitted as `op`, whose result is the top operand, for a branch to fuse with.
    void noteCompare(uint32_t op, uint32_t compare, bool immediate) {
        if (compare == kWasmNone || !emitting())
            return;
        compareOp = op;
        compareIndex = compare;
        compareImmediate = immediate;
    }

    // Fuses the comparison whose result is the condition at the top of the stack with a branch that it decides, BrIf or
    // else BrUnless, at `distance`, if the comparison was the last instruction emitted. Returns the branch's
    // instruction, or kWasmNone.
    uint32_t fuseBranch(bool unless, uint32_t distance) {
        if (compareOp == kWasmNone || compareOp != module->code.count - 1)
            return kWasmNone;
        WasmOp& op = module->code.data[compareOp];
        if (compareIndex == 10) {
            // eqz: a branch if it is zero is a branch unless it is nonzero.
            op = {wasmHandlers[unless ? WasmOpcode_BrIf : WasmOpcode_BrUnless], distance, op.b, 0, 0};
        } else {
            uint32_t form = compareIndex * 4 + (unless ? 2 : 0) + (compareImmediate ? 1 : 0);
            op.handler = wasmHandlers[WasmOpcode_BrIfI32Eq + form];
            op.a = distance;
        }
        uint32_t fused = compareOp;
        compareOp = kWasmNone;
        return fused;
    }
    // Returns true if a function of `type` may be called in tail position: its results match the running function's
    // (wasm-core-2/#tail-calls).
    bool resultsMatch(const PrWasmFuncType& type) const {
        const Label& function = labels.data[0];
        if (type.resultCount != function.type.resultCount)
            return false;
        const PrWasmValueType* results = function.type.resultTypes();
        for (uint32_t i = 0; i < type.resultCount; ++i) {
            if (!matches(type.types[type.paramCount + i], results[i]))
                return false;
        }
        return true;
    }

    // Reads a type index that names a function type, and writes its type.
    bool readFuncType(const PrWasmFuncType** out) {
        uint32_t index = reader->varU32();
        if (failed())
            return false;
        if (index >= module->types.count)
            return fail("unknown type");
        const WasmTypeDef* def = wasmModuleType(module, index);
        if (def->kind != WasmTypeKind_Func)
            return fail("type mismatch");
        *out = &def->function;
        return true;
    }

    // Reads a type index that names a type of `kind`, and writes the index and its type.
    bool readTypeOf(WasmTypeKind kind, uint32_t* index, const WasmTypeDef** def) {
        *index = reader->varU32();
        if (failed())
            return false;
        if (*index >= module->types.count)
            return fail("unknown type");
        *def = wasmModuleType(module, *index);
        if ((*def)->kind != kind)
            return fail("type mismatch");
        return true;
    }

    // The reference type of the module's type `index`.
    PrWasmValueType refTypeOf(uint32_t index, bool nullable) const {
        return prWasmRefType(wasmHeapTypeOf(module->types.data[index]), nullable);
    }

    bool readDataIndex(uint32_t* data) {
        *data = reader->varU32();
        if (failed())
            return false;
        if (!hasDataCount)
            return fail("data count section required");
        if (*data >= dataCount)
            return fail("unknown data segment");
        return true;
    }

    bool readElemIndex(uint32_t* elem) {
        *elem = reader->varU32();
        if (failed())
            return false;
        if (*elem >= module->elems.count)
            return fail("unknown elem segment");
        return true;
    }

    // Reads a heap type and writes the reference type of it that `nullable` says.
    bool readRefType(bool nullable, PrWasmValueType* type) {
        PrWasmHeapType heap = wasmReadHeapType(reader, module);
        if (failed())
            return false;
        *type = prWasmRefType(heap, nullable);
        return true;
    }

    // The cast target of a reference type (wasmCastTarget).
    uint64_t castTarget(PrWasmValueType type) const {
        PrWasmHeapType heap = prWasmRefTypeHeap(type);
        const WasmTypeDef* concrete = heap >= kPrWasmHeapTypeConcrete ? wasmHeapTypeDef(module->engine, heap) : nullptr;
        return wasmCastTarget(heap, concrete, prWasmRefTypeIsNullable(type));
    }

    // Pops a reference of the hierarchy of `type`, which a cast to `type` takes.
    PrWasmValueType popCastOperand(PrWasmValueType type) {
        return pop(prWasmRefType(wasmHeapTypeTop(module->engine, prWasmRefTypeHeap(type)), true));
    }

    // Reads a tag index, and writes the tag's type.
    bool readTag(uint32_t* index, const PrWasmFuncType** type) {
        *index = reader->varU32();
        if (failed())
            return false;
        if (*index >= module->tags.count)
            return fail("unknown tag");
        *type = &wasmModuleType(module, module->tags.data[*index])->function;
        return true;
    }

    // Begins a handler for the block whose label was just pushed, if its code is compiled.
    void beginHandler() {
        Label& label = labels.last();
        if (label.dead)
            return;
        label.range = module->catchRanges.count;
        module->catchRanges.push({
            .start = module->code.count,
            .end = module->code.count,
            .label = labels.count - 1,
            .delegate = kWasmNoDelegate,
            .firstClause = module->catchClauses.count,
        });
    }

    // Ends the instructions that a handler covers, at the first catch of a legacy try or at a block's end.
    void endHandlerRange(const Label& label) {
        if (label.range != kWasmNone && label.kind == LabelKind_Try)
            module->catchRanges.data[label.range].end = module->code.count;
        else if (label.range != kWasmNone && label.kind == LabelKind_TryTable)
            module->catchRanges.data[label.range].end = module->code.count;
    }

    // Ends a block's handler: a legacy try's clauses join the module's, together.
    void endHandler(const Label& label) {
        endHandlerRange(label);
        if (label.range == kWasmNone || label.kind == LabelKind_TryTable)
            return;
        WasmCatchRange& range = module->catchRanges.data[label.range];
        range.firstClause = module->catchClauses.count;
        uint32_t kept = 0;
        for (uint32_t i = 0; i < legacyClauses.count; ++i) {
            if (legacyRanges.data[i] == label.range) {
                module->catchClauses.push(legacyClauses.data[i]);
            } else {
                legacyClauses.data[kept] = legacyClauses.data[i];
                legacyRanges.data[kept++] = legacyRanges.data[i];
            }
        }
        legacyClauses.count = kept;
        legacyRanges.count = kept;
        range.clauseCount = module->catchClauses.count - range.firstClause;
    }

    bool instruction(uint8_t opcode);
    bool calls(uint8_t opcode);
    bool exceptions(uint8_t opcode);
    bool tryTable();
    bool nullBranches(uint8_t opcode);
    bool castBranches(uint32_t code);
    bool structs(uint32_t code);
    bool arrays(uint32_t code);
    bool gc();
    bool simd();
    bool prefixed();
};

// The value type that a field's storage type holds on the stack: i32 for a packed one.
PrWasmValueType unpacked(const WasmFieldType& field) {
    return field.packed != WasmPacked_None ? PrWasmValueType_I32 : field.type;
}

// Returns true if an array's element of `source` may be copied into one of `destination`: the same packed type, or a
// value type that matches.
bool storageMatches(const WasmEngine* engine, const WasmFieldType& source, const WasmFieldType& destination) {
    if (source.packed != WasmPacked_None || destination.packed != WasmPacked_None)
        return source.packed == destination.packed;
    return wasmValueTypeMatches(engine, source.type, destination.type);
}

// The instructions that read a field of `size` bytes, sign-extending a packed one if `isSigned`, and that write one.
WasmOpcode fieldGetOpcode(WasmOpcode first, uint32_t size, bool isSigned) {
    switch (size) {
        case 1:
            return WasmOpcode(first + (isSigned ? 0 : 1));
        case 2:
            return WasmOpcode(first + (isSigned ? 2 : 3));
        case 4:
            return WasmOpcode(first + 4);
        case 8:
            return WasmOpcode(first + 5);
        default:
            return WasmOpcode(first + 6);
    }
}

WasmOpcode fieldSetOpcode(WasmOpcode first, uint32_t size) {
    switch (size) {
        case 1:
            return first;
        case 2:
            return WasmOpcode(first + 1);
        case 4:
            return WasmOpcode(first + 2);
        case 8:
            return WasmOpcode(first + 3);
        default:
            return WasmOpcode(first + 4);
    }
}

// struct.new (0), struct.new_default (1), struct.get (2), struct.get_s (3), struct.get_u (4) and struct.set (5).
bool Compiler::structs(uint32_t code) {
    uint32_t index = 0;
    const WasmTypeDef* def = nullptr;
    if (!readTypeOf(WasmTypeKind_Struct, &index, &def))
        return false;
    if (code <= 1) {
        uint32_t first = slot(height() - (code == 0 ? def->fieldCount : 0));
        // The fields' values are the frame's while the allocation runs.
        safepoint(height());
        if (code == 0) {
            for (uint32_t i = def->fieldCount; i-- > 0;)
                pop(unpacked(def->fields[i]));
        } else {
            for (uint32_t i = 0; i < def->fieldCount; ++i) {
                if (!wasmValueTypeIsDefaultable(def->fields[i].type))
                    return fail("field type is not defaultable");
            }
        }
        if (failed())
            return false;
        push(refTypeOf(index, false));
        emit(code == 0 ? WasmOpcode_StructNew : WasmOpcode_StructNewDefault, first, index);
        return !failed();
    }
    uint32_t field = reader->varU32();
    if (failed())
        return false;
    if (field >= def->fieldCount)
        return fail("unknown field");
    const WasmFieldType& type = def->fields[field];
    if (code == 5) {
        if (!type.isMutable)
            return fail("field is immutable");
        uint32_t reference = slot(height() - 2);
        pop(unpacked(type));
        pop(refTypeOf(index, true));
        WasmOpcode set = type.traced ? WasmOpcode_StructSetRef : fieldSetOpcode(WasmOpcode_StructSet8, type.size);
        emit(set, reference, reference + 1, type.offset);
        return !failed();
    }
    if ((code == 2) != (type.packed == WasmPacked_None))
        return fail(code == 2 ? "field is packed" : "field is unpacked");
    uint32_t reference = slot(height() - 1);
    pop(refTypeOf(index, true));
    push(unpacked(type));
    emit(fieldGetOpcode(WasmOpcode_StructGet8S, type.size, code == 3), reference, type.offset);
    return !failed();
}

// The array instructions, from array.new (6) to array.init_elem (19), but for array.len (15).
bool Compiler::arrays(uint32_t code) {
    uint32_t index = 0;
    const WasmTypeDef* def = nullptr;
    if (!readTypeOf(WasmTypeKind_Array, &index, &def))
        return false;
    const WasmFieldType& element = def->fields[0];
    PrWasmValueType value = unpacked(element);
    PrWasmValueType nullableRef = refTypeOf(index, true);
    bool numeric = element.packed != WasmPacked_None || !prWasmValueTypeIsReference(element.type);
    if (code >= 14 && code != 15 && !element.isMutable)
        return fail("array is immutable");
    switch (code) {
        case 6:
        case 7: {
            uint32_t first = slot(height() - (code == 6 ? 2 : 1));
            safepoint(height());
            pop(PrWasmValueType_I32);
            if (code == 6)
                pop(value);
            else if (!wasmValueTypeIsDefaultable(element.type))
                return fail("array type is not defaultable");
            push(refTypeOf(index, false));
            emit(code == 6 ? WasmOpcode_ArrayNew : WasmOpcode_ArrayNewDefault, first, index);
            return !failed();
        }
        case 8: {
            uint32_t count = reader->varU32();
            if (failed())
                return false;
            if (count > kWasmMaxFixedOperands)
                return fail("array.new_fixed has too many operands", PrStatus_NotSupported);
            if (count > height() - labels.last().height && !labels.last().unreachable)
                return fail("type mismatch");
            uint32_t first = slot(height() >= count ? height() - count : 0);
            safepoint(height());
            for (uint32_t i = 0; i < count && !failed(); ++i)
                pop(value);
            push(refTypeOf(index, false));
            emit(WasmOpcode_ArrayNewFixed, first, index, count);
            return !failed();
        }
        case 9:
        case 10: {
            uint32_t segment = 0;
            if (code == 9) {
                if (!numeric)
                    return fail("array type is not numeric or vector");
                if (!readDataIndex(&segment))
                    return false;
            } else {
                if (!readElemIndex(&segment))
                    return false;
                if (!matches(module->elems.data[segment].type, element.type) || numeric)
                    return fail("type mismatch");
            }
            uint32_t first = slot(height() - 2);
            safepoint(height());
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            push(refTypeOf(index, false));
            emit(code == 9 ? WasmOpcode_ArrayNewData : WasmOpcode_ArrayNewElem, first, index, segment);
            return !failed();
        }
        case 11:
        case 12:
        case 13: {
            if ((code == 11) != (element.packed == WasmPacked_None))
                return fail(code == 11 ? "array is packed" : "array is unpacked");
            uint32_t reference = slot(height() - 2);
            pop(PrWasmValueType_I32);
            pop(nullableRef);
            push(value);
            emit(fieldGetOpcode(WasmOpcode_ArrayGet8S, element.size, code == 12), reference);
            return !failed();
        }
        case 14: {
            uint32_t reference = slot(height() - 3);
            pop(value);
            pop(PrWasmValueType_I32);
            pop(nullableRef);
            WasmOpcode set = fieldSetOpcode(WasmOpcode_ArraySet8, element.size);
            if (element.traced)
                set = WasmOpcode_ArraySetRef;
            emit(set, reference);
            return !failed();
        }
        case 16: {
            uint32_t reference = slot(height() - 4);
            pop(PrWasmValueType_I32);
            pop(value);
            pop(PrWasmValueType_I32);
            pop(nullableRef);
            emit(WasmOpcode_ArrayFill, reference, element.size, element.traced ? 1 : 0);
            return !failed();
        }
        case 17: {
            uint32_t sourceIndex = 0;
            const WasmTypeDef* source = nullptr;
            if (!readTypeOf(WasmTypeKind_Array, &sourceIndex, &source))
                return false;
            if (!storageMatches(module->engine, source->fields[0], element))
                return fail("array types do not match");
            uint32_t reference = slot(height() - 5);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            pop(refTypeOf(sourceIndex, true));
            pop(PrWasmValueType_I32);
            pop(nullableRef);
            emit(WasmOpcode_ArrayCopy, reference, element.size, element.traced ? 1 : 0);
            return !failed();
        }
        case 18:
        case 19: {
            uint32_t segment = 0;
            if (code == 18) {
                if (!numeric)
                    return fail("array type is not numeric or vector");
                if (!readDataIndex(&segment))
                    return false;
            } else {
                if (!readElemIndex(&segment))
                    return false;
                if (!matches(module->elems.data[segment].type, element.type) || numeric)
                    return fail("type mismatch");
            }
            uint32_t reference = slot(height() - 4);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            pop(nullableRef);
            emit(code == 18 ? WasmOpcode_ArrayInitData : WasmOpcode_ArrayInitElem, reference, element.size, segment,
                element.traced ? 1 : 0);
            return !failed();
        }
        default:
            return fail("illegal opcode");
    }
}

// br_on_cast (24) and br_on_cast_fail (25): a branch that a cast of the reference on the stack, from rt1 to rt2,
// decides. The label takes the values below the reference and then a reference: rt2 if the cast succeeding branches,
// and rt1 without what rt2 holds if its failing does. The reference that stays is of the other one.
bool Compiler::castBranches(uint32_t code) {
    uint8_t flags = reader->byte();
    uint32_t depth = reader->varU32();
    if (failed())
        return false;
    if (flags > 3)
        return fail("malformed cast flags");
    PrWasmValueType from = PrWasmValueType_None;
    PrWasmValueType to = PrWasmValueType_None;
    if (!readRefType((flags & 1) != 0, &from) || !readRefType((flags & 2) != 0, &to))
        return false;
    Label* label = this->label(depth);
    if (label == nullptr)
        return false;
    if (!matches(to, from))
        return fail("type mismatch");
    // What fails a cast to `to`: `from`, without null if `to` holds it.
    PrWasmValueType difference = prWasmRefType(prWasmRefTypeHeap(from),
        prWasmRefTypeIsNullable(from) && !prWasmRefTypeIsNullable(to));
    PrWasmValueType branched = code == 24 ? to : difference;
    PrWasmValueType kept = code == 24 ? difference : to;
    const PrWasmValueType* types = nullptr;
    uint32_t count = 0;
    labelTypes(*label, &types, &count);
    uint32_t labelIndex = labels.count - 1 - depth;
    if (count == 0 || !prWasmValueTypeIsReference(types[count - 1]) || !matches(branched, types[count - 1]))
        return fail("type mismatch");
    uint32_t reference = slot(height() - 1);
    pop(from);
    uint32_t first = slot(height() - (count - 1));
    popTypes(types, count - 1);
    pushTypes(types, count - 1);
    if (failed())
        return false;
    uint64_t cast = castTarget(to);
    uint32_t destination = slot(labels.data[labelIndex].base);
    WasmOpcode taken = code == 24 ? WasmOpcode_BrOnCast : WasmOpcode_BrOnCastFail;
    WasmOpcode skipped = code == 24 ? WasmOpcode_BrOnCastFail : WasmOpcode_BrOnCast;
    if (destination == first) {
        target(emitImmediate(taken, 0, reference, cast), labelIndex);
    } else {
        emitImmediate(skipped, 2, reference, cast);
        target(emit(WasmOpcode_BrCopy, 0, first, destination, slotsOf(types, count)), labelIndex);
    }
    push(kept);
    return true;
}

// The instructions of the 0xfd prefix: vectors (wasm-core-2/#vector-instructions).
bool Compiler::simd() {
    uint32_t code = reader->varU32();
    if (failed())
        return false;
    switch (code) {
        case 0x00: {
            uint64_t offset = 0;
            if (!readMemArg(4, &offset))
                return false;
            uint32_t address = slot(height() - 1);
            pop(PrWasmValueType_I32);
            push(PrWasmValueType_V128);
            emitImmediate(WasmOpcode_V128Load, address, address, offset);
            return !failed();
        }
        case 0x0b: {
            uint64_t offset = 0;
            if (!readMemArg(4, &offset))
                return false;
            uint32_t address = slot(height() - 2);
            uint32_t value = slot(height() - 1);
            pop(PrWasmValueType_V128);
            pop(PrWasmValueType_I32);
            emitImmediate(WasmOpcode_V128Store, address, value, offset);
            return !failed();
        }
        case 0x0c: {
            uint64_t low = reader->fixedU64();
            uint64_t high = reader->fixedU64();
            if (failed())
                return false;
            push(PrWasmValueType_V128);
            emitImmediate(WasmOpcode_Const128, slot(height() - 1), 0, low);
            emitImmediate(WasmOpcode_Const128, 0, 0, high);
            return true;
        }
        default:
            break;
    }
    if (code >= 256 || kWasmSimdInstructions[code].kind == WasmSimdKind_None) {
        if (code >= 0x100 && code <= 0x113)
            return fail("relaxed SIMD is not supported", PrStatus_NotSupported);
        return fail("illegal opcode");
    }
    const WasmSimdInstruction& instruction = kWasmSimdInstructions[code];
    constexpr PrWasmValueType V128 = PrWasmValueType_V128;
    switch (instruction.kind) {
        case WasmSimdKind_Load: {
            uint64_t offset = 0;
            if (!readMemArg(instruction.param, &offset))
                return false;
            uint32_t address = slot(height() - 1);
            pop(PrWasmValueType_I32);
            push(V128);
            emitImmediate(instruction.opcode, address, address, offset);
            return !failed();
        }
        case WasmSimdKind_LoadLane:
        case WasmSimdKind_StoreLane: {
            uint64_t offset = 0;
            if (!readMemArg(instruction.param, &offset))
                return false;
            uint8_t lane = reader->byte();
            if (failed())
                return false;
            if (lane >= 16u >> instruction.param)
                return fail("invalid lane index");
            uint32_t address = slot(height() - 2);
            pop(V128);
            pop(PrWasmValueType_I32);
            if (instruction.kind == WasmSimdKind_LoadLane)
                push(V128);
            emitImmediate(instruction.opcode, address, lane, offset);
            return !failed();
        }
        case WasmSimdKind_Shuffle: {
            uint32_t lanes[4] = {};
            const uint8_t* bytes = reader->bytes(16);
            if (bytes == nullptr)
                return fail("unexpected end");
            for (uint32_t i = 0; i < 16; ++i) {
                if (bytes[i] >= 32)
                    return fail("invalid lane index");
            }
            prMemCopy(lanes, bytes, 16);
            uint32_t x = slot(height() - 2);
            uint32_t y = slot(height() - 1);
            pop(V128);
            pop(V128);
            push(V128);
            emit(instruction.opcode, x, x, y);
            // The lanes are the next instruction's operands, which the handler reads and steps over.
            emit(WasmOpcode_Unreachable, lanes[0], lanes[1], lanes[2], lanes[3]);
            return !failed();
        }
        case WasmSimdKind_Unary:
        case WasmSimdKind_Test: {
            uint32_t x = slot(height() - 1);
            pop(V128);
            push(instruction.kind == WasmSimdKind_Test ? PrWasmValueType_I32 : V128);
            emit(instruction.opcode, x, x);
            return !failed();
        }
        case WasmSimdKind_Binary:
        case WasmSimdKind_Shift: {
            uint32_t x = slot(height() - 2);
            uint32_t y = slot(height() - 1);
            pop(instruction.kind == WasmSimdKind_Shift ? PrWasmValueType_I32 : V128);
            pop(V128);
            push(V128);
            emit(instruction.opcode, x, x, y);
            return !failed();
        }
        case WasmSimdKind_Ternary: {
            uint32_t x = slot(height() - 3);
            uint32_t y = slot(height() - 2);
            uint32_t z = slot(height() - 1);
            pop(V128);
            pop(V128);
            pop(V128);
            push(V128);
            emit(instruction.opcode, x, x, y, z);
            return !failed();
        }
        case WasmSimdKind_Splat: {
            uint32_t x = slot(height() - 1);
            pop(instruction.scalar);
            push(V128);
            emit(instruction.opcode, x, x);
            return !failed();
        }
        case WasmSimdKind_Extract:
        case WasmSimdKind_Replace: {
            uint8_t lane = reader->byte();
            if (failed())
                return false;
            if (lane >= instruction.param)
                return fail("invalid lane index");
            if (instruction.kind == WasmSimdKind_Extract) {
                uint32_t x = slot(height() - 1);
                pop(V128);
                push(instruction.scalar);
                emit(instruction.opcode, x, x, 0, lane);
            } else {
                uint32_t x = slot(height() - 2);
                uint32_t value = slot(height() - 1);
                pop(instruction.scalar);
                pop(V128);
                push(V128);
                emit(instruction.opcode, x, x, value, lane);
            }
            return !failed();
        }
        default:
            return fail("illegal opcode");
    }
}

// The instructions of the 0xfb prefix: structs, arrays, casts, conversions and i31.
bool Compiler::gc() {
    uint32_t code = reader->varU32();
    if (failed())
        return false;
    if (code <= 5)
        return structs(code);
    if (code <= 19 && code != 15)
        return arrays(code);
    switch (code) {
        case 15: {
            uint32_t reference = slot(height() - 1);
            pop(PrWasmValueType_ArrayRef);
            push(PrWasmValueType_I32);
            emit(WasmOpcode_ArrayLen, reference);
            return !failed();
        }
        case 20:
        case 21:
        case 22:
        case 23: {
            PrWasmValueType type = PrWasmValueType_None;
            if (!readRefType(code == 21 || code == 23, &type))
                return false;
            uint32_t reference = slot(height() - 1);
            popCastOperand(type);
            bool test = code <= 21;
            push(test ? PrWasmValueType_I32 : type);
            emitImmediate(test ? WasmOpcode_RefTest : WasmOpcode_RefCast, reference, 0, castTarget(type));
            return !failed();
        }
        case 24:
        case 25:
            return castBranches(code);
        case 26:
        case 27: {
            // The any and extern hierarchies share their references, so a conversion changes only the type.
            PrWasmHeapType from = code == 26 ? PrWasmHeapType_Extern : PrWasmHeapType_Any;
            PrWasmValueType type = pop(prWasmRefType(from, true));
            bool nullable = type == kUnknown || prWasmRefTypeIsNullable(type);
            push(prWasmRefType(code == 26 ? PrWasmHeapType_Any : PrWasmHeapType_Extern, nullable));
            return !failed();
        }
        case 28: {
            uint32_t value = slot(height() - 1);
            pop(PrWasmValueType_I32);
            push(prWasmRefType(PrWasmHeapType_I31, false));
            emit(WasmOpcode_RefI31, value);
            return !failed();
        }
        case 29:
        case 30: {
            uint32_t reference = slot(height() - 1);
            pop(PrWasmValueType_I31Ref);
            push(PrWasmValueType_I32);
            emit(code == 29 ? WasmOpcode_I31GetS : WasmOpcode_I31GetU, reference);
            return !failed();
        }
        default:
            return fail("illegal opcode");
    }
}

// return_call (0x12), return_call_indirect (0x13), call_ref (0x14) and return_call_ref (0x15). A call in tail position
// takes the running function's frame and returns its results to the running function's caller.
bool Compiler::calls(uint8_t opcode) {
    bool tail = opcode != 0x14;
    if (opcode == 0x12) {
        uint32_t function = reader->varU32();
        if (failed())
            return false;
        if (function >= module->functions.count)
            return fail("unknown function");
        const PrWasmFuncType& type = *wasmModuleFunctionType(module, function);
        if (!resultsMatch(type))
            return fail("type mismatch");
        uint32_t arguments = slot(height() - type.paramCount);
        popTypes(type.types, type.paramCount);
        emit(WasmOpcode_ReturnCall, function, arguments);
        setUnreachable();
        return !failed();
    }
    if (opcode == 0x13) {
        uint32_t typeIndex = reader->varU32();
        uint32_t table = 0;
        if (!readTableIndex(&table))
            return false;
        if (typeIndex >= module->types.count)
            return fail("unknown type");
        const WasmTypeDef* def = wasmModuleType(module, typeIndex);
        if (def->kind != WasmTypeKind_Func || !resultsMatch(def->function) ||
                !matches(module->tables.data[table].type.element, PrWasmValueType_FuncRef))
            return fail("type mismatch");
        const PrWasmFuncType& type = def->function;
        uint32_t index = slot(height() - 1);
        uint32_t arguments = slot(height() - 1 - type.paramCount);
        pop(PrWasmValueType_I32);
        popTypes(type.types, type.paramCount);
        emit(WasmOpcode_ReturnCallIndirect, typeIndex, arguments, index, table);
        setUnreachable();
        return !failed();
    }
    // call_ref and return_call_ref take a reference to a function of the type, which may be null and then traps.
    const PrWasmFuncType* type = nullptr;
    if (!readFuncType(&type))
        return false;
    if (tail && !resultsMatch(*type))
        return fail("type mismatch");
    uint32_t reference = slot(height() - 1);
    uint32_t arguments = slot(height() - 1 - type->paramCount);
    if (!tail && height() >= 1 + type->paramCount)
        safepoint(height() - 1 - type->paramCount);
    pop(prWasmRefType(wasmHeapTypeOf(wasmFuncTypeDef(type)->function.head.index), true));
    popTypes(type->types, type->paramCount);
    if (tail) {
        emit(WasmOpcode_ReturnCallRef, reference, arguments);
        setUnreachable();
    } else {
        pushTypes(type->types + type->paramCount, type->resultCount);
        emit(WasmOpcode_CallRef, reference, arguments);
    }
    return !failed();
}

// try_table (0x1f): a block whose clauses, checked against the labels outside it, take the exceptions that its
// instructions throw. Each clause continues at a pad before the block, a branch to its label, where the handler has put
// the values that the label takes.
bool Compiler::tryTable() {
    BlockType type;
    if (!readBlockType(&type))
        return false;
    uint32_t count = reader->varU32();
    if (failed())
        return false;
    RawArray<WasmCatchClause> clauses{};
    RawArray<uint32_t> targets{};
    for (uint32_t i = 0; i < count && !failed(); ++i) {
        uint8_t kind = reader->byte();
        if (failed())
            break;
        if (kind > WasmCatchKind_CatchAllRef) {
            fail("malformed catch clause");
            break;
        }
        uint32_t tag = 0;
        const PrWasmFuncType* tagType = nullptr;
        if ((kind == WasmCatchKind_Catch || kind == WasmCatchKind_CatchRef) && !readTag(&tag, &tagType))
            break;
        uint32_t depth = reader->varU32();
        Label* to = failed() ? nullptr : label(depth);
        if (to == nullptr)
            break;
        // The values that the clause gives: the tag's arguments, the exception's reference, or both.
        RawArray<PrWasmValueType> given{};
        if (tagType != nullptr)
            given.append(tagType->types, tagType->paramCount);
        if (kind == WasmCatchKind_CatchRef || kind == WasmCatchKind_CatchAllRef)
            given.push(prWasmRefType(PrWasmHeapType_Exn, false));
        const PrWasmValueType* types = nullptr;
        uint32_t typeCount = 0;
        labelTypes(*to, &types, &typeCount);
        bool same = typeCount == given.count;
        for (uint32_t t = 0; same && t < typeCount; ++t)
            same = matches(given.data[t], types[t]);
        given.reset();
        if (!same) {
            fail("type mismatch");
            break;
        }
        uint32_t labelIndex = labels.count - 1 - depth;
        clauses.push({.kind = kind, .tag = tag, .slot = slot(to->base), .target = 0});
        targets.push(labelIndex);
    }
    if (failed()) {
        clauses.reset();
        targets.reset();
        return false;
    }
    if (emitting()) {
        uint32_t skip = emit(WasmOpcode_Br);
        for (uint32_t i = 0; i < clauses.count; ++i) {
            clauses.data[i].target = emit(WasmOpcode_Br);
            target(clauses.data[i].target, targets.data[i]);
        }
        module->code.data[skip].a = module->code.count - skip;
    }
    beginBlock(LabelKind_TryTable, type);
    beginHandler();
    Label& label = labels.last();
    if (label.range != kWasmNone) {
        module->catchClauses.append(clauses.data, clauses.count);
        module->catchRanges.data[label.range].clauseCount = clauses.count;
    }
    clauses.reset();
    targets.reset();
    return !failed();
}

// throw (0x08), throw_ref (0x0a), and the legacy try (0x06), catch (0x07), rethrow (0x09), delegate (0x18) and
// catch_all (0x19). A legacy catch continues where its code begins, with the exception kept below the tag's arguments.
bool Compiler::exceptions(uint8_t opcode) {
    switch (opcode) {
        case 0x08: {
            uint32_t tag = 0;
            const PrWasmFuncType* type = nullptr;
            if (!readTag(&tag, &type))
                return false;
            if (height() >= type->paramCount)
                safepoint(height());
            uint32_t first = slot(height() - type->paramCount);
            popTypes(type->types, type->paramCount);
            emit(WasmOpcode_Throw, first, tag);
            setUnreachable();
            return !failed();
        }
        case 0x0a: {
            uint32_t reference = slot(height() - 1);
            pop(PrWasmValueType_ExnRef);
            emit(WasmOpcode_ThrowRef, reference);
            setUnreachable();
            return !failed();
        }
        case 0x06: {
            BlockType type;
            if (!readBlockType(&type))
                return false;
            beginBlock(LabelKind_Try, type);
            beginHandler();
            return !failed();
        }
        case 0x07:
        case 0x19: {
            Label& label = labels.last();
            if (label.kind != LabelKind_Try && label.kind != LabelKind_Catch)
                return fail(opcode == 0x07 ? "catch without try" : "catch_all without try");
            uint32_t tag = 0;
            const PrWasmFuncType* type = nullptr;
            if (opcode == 0x07 && !readTag(&tag, &type))
                return false;
            checkResults(label);
            if (failed())
                return false;
            // The section before falls through to the end, its results down over a catch's exception.
            branch(labels.count - 1, slot(label.height), slotsOf(label.type.resultTypes(), label.type.resultCount));
            endHandlerRange(label);
            label.kind = opcode == 0x07 ? LabelKind_Catch : LabelKind_CatchAll;
            label.unreachable = false;
            resetInits(label.initsHeight);
            truncate(label.base);
            push(prWasmRefType(PrWasmHeapType_Exn, false));
            label.height = label.base + 1;
            if (type != nullptr)
                pushTypes(type->types, type->paramCount);
            if (label.range != kWasmNone) {
                WasmCatchKind kind = opcode == 0x07 ? WasmCatchKind_LegacyCatch : WasmCatchKind_LegacyCatchAll;
                legacyClauses.push({.kind = kind, .tag = tag, .slot = slot(label.base), .target = module->code.count});
                legacyRanges.push(label.range);
            }
            return true;
        }
        case 0x09: {
            uint32_t depth = reader->varU32();
            Label* to = failed() ? nullptr : label(depth);
            if (to == nullptr)
                return false;
            if (to->kind != LabelKind_Catch && to->kind != LabelKind_CatchAll)
                return fail("invalid rethrow label");
            emit(WasmOpcode_ThrowRef, slot(to->base));
            setUnreachable();
            return true;
        }
        case 0x18: {
            uint32_t depth = reader->varU32();
            if (failed())
                return false;
            Label& label = labels.last();
            if (label.kind != LabelKind_Try)
                return fail("delegate without try");
            // The label is of the block around the try, whose own label it does not count.
            if (depth >= labels.count - 1)
                return fail("unknown label");
            checkResults(label);
            resetInits(label.initsHeight);
            if (failed())
                return false;
            if (label.range != kWasmNone)
                module->catchRanges.data[label.range].delegate = labels.count - 2 - depth;
            endHandler(label);
            patch(label, module->code.count);
            Label ended = label;
            labels.pop();
            truncate(ended.base);
            pushTypes(ended.type.resultTypes(), ended.type.resultCount);
            return true;
        }
        default:
            return fail("illegal opcode");
    }
}

// br_on_null (0xd5) and br_on_non_null (0xd6): a branch that a reference's nullness decides. br_on_null carries the
// label's values and leaves the reference, now non-null, when it does not branch. br_on_non_null carries the label's
// values and then the non-null reference, and drops it when it does not branch.
bool Compiler::nullBranches(uint8_t opcode) {
    uint32_t depth = reader->varU32();
    Label* to = failed() ? nullptr : label(depth);
    if (to == nullptr)
        return false;
    const PrWasmValueType* types = nullptr;
    uint32_t count = 0;
    labelTypes(*to, &types, &count);
    uint32_t labelIndex = labels.count - 1 - depth;
    uint32_t reference = slot(height() - 1);
    PrWasmValueType type = pop();
    if (type != kUnknown && !prWasmValueTypeIsReference(type))
        return fail("type mismatch");
    PrWasmValueType nonNull = type == kUnknown ? kUnknown : prWasmRefType(prWasmRefTypeHeap(type), false);
    uint32_t destination = slot(labels.data[labelIndex].base);
    if (opcode == 0xd5) {
        uint32_t first = slot(height() - count);
        popTypes(types, count);
        pushTypes(types, count);
        if (failed())
            return false;
        if (count == 0 || destination == first) {
            target(emit(WasmOpcode_BrOnNull, 0, reference), labelIndex);
        } else {
            emit(WasmOpcode_BrOnNonNull, 2, reference);
            target(emit(WasmOpcode_BrCopy, 0, first, destination, slotsOf(types, count)), labelIndex);
        }
        push(nonNull);
        return true;
    }
    if (count == 0 || !prWasmValueTypeIsReference(types[count - 1]) || !matches(nonNull, types[count - 1]))
        return fail("type mismatch");
    // The values below the reference, which the branch carries with the reference after them.
    uint32_t first = slot(height() - (count - 1));
    popTypes(types, count - 1);
    pushTypes(types, count - 1);
    if (failed())
        return false;
    if (destination == first) {
        target(emit(WasmOpcode_BrOnNonNull, 0, reference), labelIndex);
    } else {
        emit(WasmOpcode_BrOnNull, 2, reference);
        target(emit(WasmOpcode_BrCopy, 0, first, destination, slotsOf(types, count)), labelIndex);
    }
    return true;
}

// The signatures of the numeric instructions from i32.eqz (0x45) to i64.extend32_s (0xc4).
NumericType numericType(uint8_t opcode) {
    constexpr PrWasmValueType I32 = PrWasmValueType_I32;
    constexpr PrWasmValueType I64 = PrWasmValueType_I64;
    constexpr PrWasmValueType F32 = PrWasmValueType_F32;
    constexpr PrWasmValueType F64 = PrWasmValueType_F64;
    constexpr PrWasmValueType None = PrWasmValueType_None;
    if (opcode == 0x45)
        return {I32, None, I32};
    if (opcode <= 0x4f)
        return {I32, I32, I32};
    if (opcode == 0x50)
        return {I64, None, I32};
    if (opcode <= 0x5a)
        return {I64, I64, I32};
    if (opcode <= 0x60)
        return {F32, F32, I32};
    if (opcode <= 0x66)
        return {F64, F64, I32};
    if (opcode <= 0x69)
        return {I32, None, I32};
    if (opcode <= 0x78)
        return {I32, I32, I32};
    if (opcode <= 0x7b)
        return {I64, None, I64};
    if (opcode <= 0x8a)
        return {I64, I64, I64};
    if (opcode <= 0x91)
        return {F32, None, F32};
    if (opcode <= 0x98)
        return {F32, F32, F32};
    if (opcode <= 0x9f)
        return {F64, None, F64};
    if (opcode <= 0xa6)
        return {F64, F64, F64};
    switch (opcode) {
        case 0xa7:
            return {I64, None, I32};
        case 0xa8:
        case 0xa9:
            return {F32, None, I32};
        case 0xaa:
        case 0xab:
            return {F64, None, I32};
        case 0xac:
        case 0xad:
            return {I32, None, I64};
        case 0xae:
        case 0xaf:
            return {F32, None, I64};
        case 0xb0:
        case 0xb1:
            return {F64, None, I64};
        case 0xb2:
        case 0xb3:
            return {I32, None, F32};
        case 0xb4:
        case 0xb5:
            return {I64, None, F32};
        case 0xb6:
            return {F64, None, F32};
        case 0xb7:
        case 0xb8:
            return {I32, None, F64};
        case 0xb9:
        case 0xba:
            return {I64, None, F64};
        case 0xbb:
            return {F32, None, F64};
        case 0xbc:
            return {F32, None, I32};
        case 0xbd:
            return {F64, None, I64};
        case 0xbe:
            return {I32, None, F32};
        case 0xbf:
            return {I64, None, F64};
        case 0xc0:
        case 0xc1:
            return {I32, None, I32};
        default:
            return {I64, None, I64};
    }
}

// Returns true for an instruction whose compilation reads its operands where they are (Compiler::sources). Any other
// finds every operand in its slot.
bool readsSources(uint8_t opcode) {
    switch (opcode) {
        case 0x04:
        case 0x0d:
        case 0x1a:
        case 0x20:
        case 0x21:
        case 0x22:
        case 0x23:
        case 0x24:
            return true;
        default:
            // The loads and stores, and the constants and numeric instructions.
            return (opcode >= 0x28 && opcode <= 0x3e) || (opcode >= 0x41 && opcode <= 0xc4);
    }
}

bool Compiler::instruction(uint8_t opcode) {
    if (!readsSources(opcode))
        materializeFrom(0);
    switch (opcode) {
        case 0x00:
            emit(WasmOpcode_Unreachable);
            setUnreachable();
            return true;
        case 0x01:
            return true;
        case 0x02:
        case 0x03: {
            BlockType type;
            if (!readBlockType(&type))
                return false;
            beginBlock(opcode == 0x02 ? LabelKind_Block : LabelKind_Loop, type);
            // A loop polls at its start, where each of its iterations begins.
            if (opcode == 0x03) {
                safepoint(height());
                emit(WasmOpcode_Poll);
            }
            return !failed();
        }
        case 0x04: {
            BlockType type;
            if (!readBlockType(&type))
                return false;
            // The block's operands start in their slots, unless the condition's comparison fuses with the branch.
            uint32_t branch = inSlots(0) && height() != 0 ? fuseBranch(true, 0) : kWasmNone;
            uint32_t condition = branch == kWasmNone ? source(height() - 1) : 0;
            pop(PrWasmValueType_I32);
            if (branch == kWasmNone) {
                materializeFrom(0);
                branch = emit(WasmOpcode_BrUnless, 0, condition);
            }
            bool live = emitting();
            beginBlock(LabelKind_If, type);
            if (live)
                labels.last().elseBranch = branch;
            return !failed();
        }
        case 0x05: {
            Label& label = labels.last();
            if (label.kind != LabelKind_If)
                return fail("else without if");
            checkResults(label);
            if (failed())
                return false;
            uint32_t op = emit(WasmOpcode_Br);
            target(op, labels.count - 1);
            if (label.elseBranch != kWasmNone) {
                uint32_t to = module->code.count;
                module->code.data[label.elseBranch].a = uint32_t(int32_t(to) - int32_t(label.elseBranch));
            }
            label.elseBranch = kWasmNone;
            label.kind = LabelKind_Else;
            label.unreachable = false;
            resetInits(label.initsHeight);
            truncate(label.height);
            pushTypes(label.type.params, label.type.paramCount);
            return true;
        }
        case 0x0b: {
            Label& label = labels.last();
            checkResults(label);
            if (label.kind == LabelKind_If) {
                // An if without an else leaves its parameters, so they must match its results.
                const PrWasmValueType* results = label.type.resultTypes();
                bool same = label.type.paramCount == label.type.resultCount;
                for (uint32_t i = 0; same && i < label.type.paramCount; ++i)
                    same = matches(label.type.params[i], results[i]);
                if (!same)
                    fail("type mismatch");
            }
            resetInits(label.initsHeight);
            if (failed())
                return false;
            // A legacy catch's results go down over the exception that it kept below them.
            if (label.kind == LabelKind_Catch || label.kind == LabelKind_CatchAll) {
                uint32_t count = slotsOf(label.type.resultTypes(), label.type.resultCount);
                if (count != 0)
                    emit(WasmOpcode_BrCopy, 1, slot(label.height), slot(label.base), count);
            }
            endHandler(label);
            uint32_t end = module->code.count;
            if (label.elseBranch != kWasmNone)
                module->code.data[label.elseBranch].a = uint32_t(int32_t(end) - int32_t(label.elseBranch));
            patch(label, end);
            if (label.kind == LabelKind_Function) {
                label.unreachable = false;
                emit(WasmOpcode_Return, slot(0), slotsOf(label.type.resultTypes(), label.type.resultCount));
                labels.pop();
                return true;
            }
            Label ended = label;
            labels.pop();
            truncate(ended.base);
            pushTypes(ended.type.resultTypes(), ended.type.resultCount);
            return true;
        }
        case 0x0c: {
            uint32_t depth = reader->varU32();
            Label* to = failed() ? nullptr : label(depth);
            if (to == nullptr)
                return false;
            const PrWasmValueType* types = nullptr;
            uint32_t count = 0;
            labelTypes(*to, &types, &count);
            uint32_t labelIndex = labels.count - 1 - depth;
            uint32_t first = slot(height() - count);
            popTypes(types, count);
            branch(labelIndex, first, slotsOf(types, count));
            setUnreachable();
            return !failed();
        }
        case 0x0d: {
            uint32_t depth = reader->varU32();
            Label* to = failed() ? nullptr : label(depth);
            if (to == nullptr)
                return false;
            const PrWasmValueType* types = nullptr;
            uint32_t count = 0;
            labelTypes(*to, &types, &count);
            uint32_t labelIndex = labels.count - 1 - depth;
            // The values that the branch carries are in their slots, unless the condition's comparison fuses with the
            // branch, which they already are for.
            uint32_t carried = height() >= 1 + count ? height() - 1 - count : 0;
            uint32_t first = slot(carried);
            uint32_t destination = slot(labels.data[labelIndex].base);
            bool copies = count != 0 && destination != first;
            uint32_t fused = height() != 0 && inSlots(carried) ? fuseBranch(copies, copies ? 2 : 0) : kWasmNone;
            uint32_t condition = fused == kWasmNone ? source(height() - 1) : 0;
            if (fused == kWasmNone && height() != 0)
                materializeFrom(carried);
            pop(PrWasmValueType_I32);
            popTypes(types, count);
            pushTypes(types, count);
            if (failed())
                return false;
            if (!copies) {
                uint32_t op = fused != kWasmNone ? fused : emit(WasmOpcode_BrIf, 0, condition);
                target(op, labelIndex);
            } else {
                if (fused == kWasmNone)
                    emit(WasmOpcode_BrUnless, 2, condition);
                uint32_t op = emit(WasmOpcode_BrCopy, 0, first, destination, slotsOf(types, count));
                target(op, labelIndex);
            }
            return true;
        }
        case 0x0e: {
            uint32_t count = reader->varU32();
            if (failed())
                return false;
            if (count > reader->end - reader->at)
                return fail("unexpected end");
            RawArray<uint32_t> depths{};
            depths.resize(count + 1);
            for (uint32_t i = 0; i <= count && !failed(); ++i) {
                depths.data[i] = reader->varU32();
                if (!failed())
                    label(depths.data[i]);
            }
            if (failed()) {
                depths.reset();
                return false;
            }
            uint32_t index = slot(height() - 1);
            pop(PrWasmValueType_I32);
            const PrWasmValueType* defaultTypes = nullptr;
            uint32_t arity = 0;
            labelTypes(labels.data[labels.count - 1 - depths.data[count]], &defaultTypes, &arity);
            uint32_t first = slot(height() - arity);
            for (uint32_t i = 0; i <= count && !failed(); ++i) {
                const PrWasmValueType* types = nullptr;
                uint32_t typeCount = 0;
                labelTypes(labels.data[labels.count - 1 - depths.data[i]], &types, &typeCount);
                if (typeCount != arity) {
                    fail("type mismatch");
                    break;
                }
                // Each target's types are checked against the operands, which stay for the next target.
                RawArray<PrWasmValueType> popped{};
                for (uint32_t t = typeCount; t-- > 0;)
                    popped.push(pop(types[t]));
                for (uint32_t t = popped.count; t-- > 0;)
                    push(popped.data[t]);
                popped.reset();
            }
            if (!failed()) {
                emit(WasmOpcode_BrTable, index, count, first, slotsOf(defaultTypes, arity));
                for (uint32_t i = 0; i <= count; ++i) {
                    uint32_t labelIndex = labels.count - 1 - depths.data[i];
                    uint32_t entry = emit(WasmOpcode_Unreachable, 0, slot(labels.data[labelIndex].base));
                    target(entry, labelIndex);
                }
            }
            depths.reset();
            setUnreachable();
            return !failed();
        }
        case 0x0f: {
            const Label& function = labels.data[0];
            uint32_t count = function.type.resultCount;
            uint32_t first = slot(height() - count);
            popTypes(function.type.resultTypes(), count);
            emit(WasmOpcode_Return, first, slotsOf(function.type.resultTypes(), count));
            setUnreachable();
            return !failed();
        }
        case 0x10: {
            uint32_t function = reader->varU32();
            if (failed())
                return false;
            if (function >= module->functions.count)
                return fail("unknown function");
            const PrWasmFuncType& type = *wasmModuleFunctionType(module, function);
            uint32_t arguments = slot(height() - type.paramCount);
            if (height() >= type.paramCount)
                safepoint(height() - type.paramCount);
            popTypes(type.types, type.paramCount);
            pushTypes(type.types + type.paramCount, type.resultCount);
            emit(WasmOpcode_Call, function, arguments);
            return !failed();
        }
        case 0x11: {
            uint32_t typeIndex = reader->varU32();
            uint32_t table = 0;
            if (!readTableIndex(&table))
                return false;
            if (typeIndex >= module->types.count)
                return fail("unknown type");
            const WasmTypeDef* def = wasmModuleType(module, typeIndex);
            if (def->kind != WasmTypeKind_Func ||
                    !wasmValueTypeMatches(module->engine, module->tables.data[table].type.element,
                        PrWasmValueType_FuncRef))
                return fail("type mismatch");
            const PrWasmFuncType& type = def->function;
            uint32_t index = slot(height() - 1);
            uint32_t arguments = slot(height() - 1 - type.paramCount);
            if (height() >= 1 + type.paramCount)
                safepoint(height() - 1 - type.paramCount);
            pop(PrWasmValueType_I32);
            popTypes(type.types, type.paramCount);
            pushTypes(type.types + type.paramCount, type.resultCount);
            emit(WasmOpcode_CallIndirect, typeIndex, arguments, index, table);
            return !failed();
        }
        case 0x1a:
            pop();
            return !failed();
        case 0x1b:
        case 0x1c: {
            PrWasmValueType declared = kUnknown;
            if (opcode == 0x1c) {
                uint32_t count = reader->varU32();
                if (failed())
                    return false;
                if (count != 1)
                    return fail("invalid result arity");
                declared = wasmReadValueType(reader, module);
                if (failed())
                    return false;
            }
            uint32_t first = slot(height() - 3);
            uint32_t second = slot(height() - 2);
            uint32_t condition = slot(height() - 1);
            pop(PrWasmValueType_I32);
            PrWasmValueType secondType = pop(declared);
            PrWasmValueType firstType = pop(declared);
            PrWasmValueType type = declared;
            if (declared == kUnknown) {
                // An untyped select takes two numbers of one type.
                if (prWasmValueTypeIsReference(firstType) || prWasmValueTypeIsReference(secondType))
                    return fail("type mismatch");
                if (firstType != kUnknown && secondType != kUnknown && firstType != secondType)
                    return fail("type mismatch");
                type = firstType != kUnknown ? firstType : secondType;
            }
            push(type);
            emit(type == PrWasmValueType_V128 ? WasmOpcode_Select128 : WasmOpcode_Select, first, second, condition);
            return !failed();
        }
        case 0x20:
        case 0x21:
        case 0x22: {
            uint32_t local = reader->varU32();
            if (failed())
                return false;
            if (local >= locals.count)
                return fail("unknown local");
            PrWasmValueType type = locals.data[local];
            if (opcode == 0x20) {
                if (initialized.data[local] == 0)
                    return fail("uninitialized local");
                pushLocal(type, localSlots.data[local]);
            } else {
                // The instruction that computed the value writes it to the local, or else the operands that read the
                // local keep its value from before the set, in their slots, and the value is copied.
                uint32_t to = localSlots.data[local];
                bool stored = height() != 0 && storeResult(to);
                if (!stored)
                    materializeLocal(to);
                uint64_t constant = 0;
                bool isConstant = !stored && constantAt(height() - 1, &constant);
                uint32_t from = stored || isConstant ? to : source(height() - 1);
                pop(type);
                if (isConstant)
                    emitImmediate(WasmOpcode_Const, to, 0, constant);
                else if (from != to)
                    emit(type == PrWasmValueType_V128 ? WasmOpcode_Copy128 : WasmOpcode_Copy, to, from);
                if (opcode == 0x22)
                    pushLocal(type, to);
                if (initialized.data[local] == 0) {
                    initialized.data[local] = 1;
                    inits.push(local);
                }
            }
            return !failed();
        }
        case 0x23:
        case 0x24: {
            uint32_t global = reader->varU32();
            if (failed())
                return false;
            if (global >= module->globals.count)
                return fail("unknown global");
            const PrWasmGlobalType& type = module->globals.data[global].type;
            bool wide = type.value == PrWasmValueType_V128;
            if (opcode == 0x23) {
                push(type.value);
                noteResult(emit(wide ? WasmOpcode_GlobalGet128 : WasmOpcode_GlobalGet, slot(height() - 1), global));
            } else {
                if (!type.isMutable)
                    return fail("global is immutable");
                uint32_t from = source(height() - 1);
                pop(type.value);
                emit(wide ? WasmOpcode_GlobalSet128 : WasmOpcode_GlobalSet, global, from);
            }
            return !failed();
        }
        case 0x25:
        case 0x26: {
            uint32_t table = 0;
            if (!readTableIndex(&table))
                return false;
            PrWasmValueType element = module->tables.data[table].type.element;
            if (opcode == 0x25) {
                uint32_t index = slot(height() - 1);
                pop(PrWasmValueType_I32);
                push(element);
                emit(WasmOpcode_TableGet, index, 0, table);
            } else {
                uint32_t index = slot(height() - 2);
                pop(element);
                pop(PrWasmValueType_I32);
                emit(WasmOpcode_TableSet, index, index + 1, table);
            }
            return !failed();
        }
        case 0x28:
            load(WasmOpcode_I32Load, 2, PrWasmValueType_I32);
            return !failed();
        case 0x29:
            load(WasmOpcode_I64Load, 3, PrWasmValueType_I64);
            return !failed();
        case 0x2a:
            load(WasmOpcode_I32Load, 2, PrWasmValueType_F32);
            return !failed();
        case 0x2b:
            load(WasmOpcode_I64Load, 3, PrWasmValueType_F64);
            return !failed();
        case 0x2c:
            load(WasmOpcode_I32Load8S, 0, PrWasmValueType_I32);
            return !failed();
        case 0x2d:
            load(WasmOpcode_I32Load8U, 0, PrWasmValueType_I32);
            return !failed();
        case 0x2e:
            load(WasmOpcode_I32Load16S, 1, PrWasmValueType_I32);
            return !failed();
        case 0x2f:
            load(WasmOpcode_I32Load16U, 1, PrWasmValueType_I32);
            return !failed();
        case 0x30:
            load(WasmOpcode_I64Load8S, 0, PrWasmValueType_I64);
            return !failed();
        case 0x31:
            load(WasmOpcode_I64Load8U, 0, PrWasmValueType_I64);
            return !failed();
        case 0x32:
            load(WasmOpcode_I64Load16S, 1, PrWasmValueType_I64);
            return !failed();
        case 0x33:
            load(WasmOpcode_I64Load16U, 1, PrWasmValueType_I64);
            return !failed();
        case 0x34:
            load(WasmOpcode_I64Load32S, 2, PrWasmValueType_I64);
            return !failed();
        case 0x35:
            load(WasmOpcode_I64Load32U, 2, PrWasmValueType_I64);
            return !failed();
        case 0x36:
            store(WasmOpcode_I32Store, 2, PrWasmValueType_I32);
            return !failed();
        case 0x37:
            store(WasmOpcode_I64Store, 3, PrWasmValueType_I64);
            return !failed();
        case 0x38:
            store(WasmOpcode_I32Store, 2, PrWasmValueType_F32);
            return !failed();
        case 0x39:
            store(WasmOpcode_I64Store, 3, PrWasmValueType_F64);
            return !failed();
        case 0x3a:
            store(WasmOpcode_I32Store8, 0, PrWasmValueType_I32);
            return !failed();
        case 0x3b:
            store(WasmOpcode_I32Store16, 1, PrWasmValueType_I32);
            return !failed();
        case 0x3c:
            store(WasmOpcode_I64Store8, 0, PrWasmValueType_I64);
            return !failed();
        case 0x3d:
            store(WasmOpcode_I64Store16, 1, PrWasmValueType_I64);
            return !failed();
        case 0x3e:
            store(WasmOpcode_I64Store32, 2, PrWasmValueType_I64);
            return !failed();
        case 0x3f:
            if (!readMemoryIndex())
                return false;
            push(PrWasmValueType_I32);
            emit(WasmOpcode_MemorySize, slot(height() - 1));
            return true;
        case 0x40: {
            if (!readMemoryIndex())
                return false;
            uint32_t pages = slot(height() - 1);
            pop(PrWasmValueType_I32);
            push(PrWasmValueType_I32);
            emit(WasmOpcode_MemoryGrow, pages);
            return !failed();
        }
        case 0x41: {
            uint32_t value = uint32_t(reader->varS32());
            if (failed())
                return false;
            pushConstant(PrWasmValueType_I32, value);
            return true;
        }
        case 0x42: {
            uint64_t value = uint64_t(reader->varS64());
            if (failed())
                return false;
            pushConstant(PrWasmValueType_I64, value);
            return true;
        }
        case 0x43: {
            uint32_t value = reader->fixedU32();
            if (failed())
                return false;
            pushConstant(PrWasmValueType_F32, value);
            return true;
        }
        case 0x44: {
            uint64_t value = reader->fixedU64();
            if (failed())
                return false;
            pushConstant(PrWasmValueType_F64, value);
            return true;
        }
        case 0xd0: {
            PrWasmHeapType heap = wasmReadHeapType(reader, module);
            if (failed())
                return false;
            push(prWasmRefType(heap, true));
            emitImmediate(WasmOpcode_Const, slot(height() - 1), 0, 0);
            return true;
        }
        case 0xd1: {
            uint32_t reference = slot(height() - 1);
            PrWasmValueType type = pop();
            if (type != kUnknown && !prWasmValueTypeIsReference(type))
                return fail("type mismatch");
            push(PrWasmValueType_I32);
            emit(WasmOpcode_RefIsNull, reference, reference);
            return !failed();
        }
        case 0xd2: {
            uint32_t function = reader->varU32();
            if (failed())
                return false;
            if (function >= module->functions.count)
                return fail("unknown function");
            if (refs->data[function] == 0)
                return fail("undeclared function reference");
            push(prWasmRefType(wasmHeapTypeOf(module->types.data[module->functions.data[function]]), false));
            emit(WasmOpcode_RefFunc, slot(height() - 1), function);
            return true;
        }
        case 0xfc:
            return prefixed();
        case 0x06:
        case 0x07:
        case 0x08:
        case 0x09:
        case 0x0a:
        case 0x18:
        case 0x19:
            return exceptions(opcode);
        case 0x1f:
            return tryTable();
        case 0x12:
        case 0x13:
        case 0x14:
        case 0x15:
            return calls(opcode);
        case 0xd4: {
            uint32_t reference = slot(height() - 1);
            PrWasmValueType type = pop();
            if (type != kUnknown && !prWasmValueTypeIsReference(type))
                return fail("type mismatch");
            push(type == kUnknown ? kUnknown : prWasmRefType(prWasmRefTypeHeap(type), false));
            emit(WasmOpcode_RefAsNonNull, reference);
            return !failed();
        }
        case 0xd5:
        case 0xd6:
            return nullBranches(opcode);
        case 0xd3: {
            uint32_t first = slot(height() - 2);
            pop(PrWasmValueType_EqRef);
            pop(PrWasmValueType_EqRef);
            push(PrWasmValueType_I32);
            emit(WasmOpcode_RefEq, first, first + 1);
            return !failed();
        }
        case 0xfb:
            return gc();
        case 0xfd:
            return simd();
        case 0xfe:
            return fail("threads are not supported", PrStatus_NotSupported);
        default:
            break;
    }
    if (opcode >= 0x45 && opcode <= 0xc4) {
        NumericType type = numericType(opcode);
        if (opcode >= 0xbc && opcode <= 0xbf) {
            // A reinterpretation keeps the bits, so it changes only the operand's type, and keeps where it is read.
            uint32_t from = height() - 1;
            uint32_t source = from < height() ? sources.data[from] : 0;
            uint64_t constant = from < height() ? constants.data[from] : 0;
            pop(type.first);
            push(type.result);
            if (from < height()) {
                sources.data[from] = source;
                constants.data[from] = constant;
            }
            return !failed();
        }
        // The numeric instructions are in the binary format's order, with the sign extensions after the
        // reinterpretations.
        WasmOpcode op = WasmOpcode(WasmOpcode_I32Eqz + (opcode - 0x45));
        if (opcode >= 0xc0)
            op = WasmOpcode(WasmOpcode_I32Extend8S + (opcode - 0xc0));
        uint32_t compare = kWasmNone;
        if (opcode == 0x45)
            compare = 10;
        else if (opcode >= 0x46 && opcode <= 0x4f)
            compare = opcode - 0x46u;
        numeric(op, type, immediateForm(opcode), compare);
        return !failed();
    }
    return fail("illegal opcode");
}

bool Compiler::prefixed() {
    uint32_t code = reader->varU32();
    if (failed())
        return false;
    if (code <= 7) {
        static constexpr NumericType kTypes[] = {
            {PrWasmValueType_F32, PrWasmValueType_None, PrWasmValueType_I32},
            {PrWasmValueType_F32, PrWasmValueType_None, PrWasmValueType_I32},
            {PrWasmValueType_F64, PrWasmValueType_None, PrWasmValueType_I32},
            {PrWasmValueType_F64, PrWasmValueType_None, PrWasmValueType_I32},
            {PrWasmValueType_F32, PrWasmValueType_None, PrWasmValueType_I64},
            {PrWasmValueType_F32, PrWasmValueType_None, PrWasmValueType_I64},
            {PrWasmValueType_F64, PrWasmValueType_None, PrWasmValueType_I64},
            {PrWasmValueType_F64, PrWasmValueType_None, PrWasmValueType_I64},
        };
        numeric(WasmOpcode(WasmOpcode_I32TruncSatF32S + code), kTypes[code], WasmOpcode_Count, kWasmNone);
        return !failed();
    }
    uint32_t a = slot(height() >= 3 ? height() - 3 : 0);
    switch (code) {
        case 8: {
            uint32_t data = reader->varU32();
            if (!readMemoryIndex())
                return false;
            if (!hasDataCount)
                return fail("data count section required");
            if (data >= dataCount)
                return fail("unknown data segment");
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            emit(WasmOpcode_MemoryInit, a, a + 1, a + 2, data);
            return !failed();
        }
        case 9: {
            uint32_t data = reader->varU32();
            if (failed())
                return false;
            if (!hasDataCount)
                return fail("data count section required");
            if (data >= dataCount)
                return fail("unknown data segment");
            emit(WasmOpcode_DataDrop, data);
            return true;
        }
        case 10:
            if (!readMemoryIndex() || !readMemoryIndex())
                return false;
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            emit(WasmOpcode_MemoryCopy, a, a + 1, a + 2);
            return !failed();
        case 11:
            if (!readMemoryIndex())
                return false;
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            emit(WasmOpcode_MemoryFill, a, a + 1, a + 2);
            return !failed();
        case 12: {
            uint32_t elem = reader->varU32();
            uint32_t table = 0;
            if (!readTableIndex(&table))
                return false;
            if (elem >= module->elems.count)
                return fail("unknown elem segment");
            if (!matches(module->elems.data[elem].type, module->tables.data[table].type.element))
                return fail("type mismatch");
            if (elem > 0xffff || table > 0xffff)
                return fail("too many segments or tables", PrStatus_NotSupported);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            emit(WasmOpcode_TableInit, a, a + 1, a + 2, elem | table << 16);
            return !failed();
        }
        case 13: {
            uint32_t elem = reader->varU32();
            if (failed())
                return false;
            if (elem >= module->elems.count)
                return fail("unknown elem segment");
            emit(WasmOpcode_ElemDrop, elem);
            return true;
        }
        case 14: {
            uint32_t destination = 0;
            uint32_t source = 0;
            if (!readTableIndex(&destination) || !readTableIndex(&source))
                return false;
            if (!matches(module->tables.data[source].type.element, module->tables.data[destination].type.element))
                return fail("type mismatch");
            if (destination > 0xffff || source > 0xffff)
                return fail("too many tables", PrStatus_NotSupported);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            pop(PrWasmValueType_I32);
            emit(WasmOpcode_TableCopy, a, a + 1, a + 2, destination | source << 16);
            return !failed();
        }
        case 15: {
            uint32_t table = 0;
            if (!readTableIndex(&table))
                return false;
            uint32_t initial = slot(height() >= 2 ? height() - 2 : 0);
            pop(PrWasmValueType_I32);
            pop(module->tables.data[table].type.element);
            push(PrWasmValueType_I32);
            emit(WasmOpcode_TableGrow, initial, initial + 1, table);
            return !failed();
        }
        case 16: {
            uint32_t table = 0;
            if (!readTableIndex(&table))
                return false;
            push(PrWasmValueType_I32);
            emit(WasmOpcode_TableSize, slot(height() - 1), table);
            return true;
        }
        case 17: {
            uint32_t table = 0;
            if (!readTableIndex(&table))
                return false;
            pop(PrWasmValueType_I32);
            pop(module->tables.data[table].type.element);
            pop(PrWasmValueType_I32);
            emit(WasmOpcode_TableFill, a, a + 1, a + 2, table);
            return !failed();
        }
        default:
            return fail("illegal opcode");
    }
}

} // namespace

bool wasmCompileFunction(WasmModule* module, uint32_t function, WasmReader* reader, const RawArray<uint8_t>& refs,
        bool hasDataCount, uint32_t dataCount) {
    const PrWasmFuncType& type = *wasmModuleFunctionType(module, function);
    Compiler compiler = {
        .module = module,
        .reader = reader,
        .refs = &refs,
        .hasDataCount = hasDataCount,
        .dataCount = dataCount,
    };
    compiler.locals.append(type.types, type.paramCount);
    for (uint32_t i = 0; i < type.paramCount; ++i)
        compiler.initialized.push(1);

    // The locals that a function may declare count its parameters.
    uint32_t groups = reader->varU32();
    uint64_t declared = type.paramCount;
    for (uint32_t i = 0; i < groups && !reader->failed(); ++i) {
        uint32_t count = reader->varU32();
        PrWasmValueType local = wasmReadValueType(reader, module);
        if (reader->failed())
            break;
        declared += count;
        if (declared > kWasmMaxLocals) {
            reader->fail("too many locals", PrStatus_NotSupported);
            break;
        }
        // A local without a default value must be set before it is read.
        uint8_t initial = wasmValueTypeIsDefaultable(local) ? 1 : 0;
        for (uint32_t l = 0; l < count; ++l) {
            compiler.locals.push(local);
            compiler.initialized.push(initial);
        }
    }
    uint32_t localSlots = 0;
    for (uint32_t i = 0; i < compiler.locals.count; ++i) {
        compiler.localSlots.push(localSlots);
        localSlots += slotsOf(compiler.locals.data[i]);
    }
    uint32_t paramSlots = slotsOf(type.types, type.paramCount);
    compiler.localCount = localSlots;
    compiler.compareOp = kWasmNone;
    compiler.resultOp = kWasmNone;
    compiler.top = localSlots;
    compiler.maxTop = localSlots;

    compiler.codeIndex = module->codes.count;
    WasmCodeRecord& record = module->codes.emplace();
    record = {.start = module->code.count, .paramSlots = paramSlots, .localSlots = localSlots - paramSlots};
    // The locals that hold traced references, which every safepoint of the function shares.
    record.localRefs = module->safepointSlots.count;
    for (uint32_t i = 0; i < compiler.locals.count; ++i) {
        WasmTrace trace = wasmValueTypeTrace(module->engine, compiler.locals.data[i]);
        if (trace != WasmTrace_None)
            module->safepointSlots.push(compiler.localSlots.data[i] | (trace == WasmTrace_Func ? kWasmFuncSlot : 0));
    }
    record.localRefCount = module->safepointSlots.count - record.localRefs;

    Label body = {
        .kind = LabelKind_Function,
        .type = {
            .params = type.types,
            .paramCount = type.paramCount,
            .results = type.types + type.paramCount,
            .resultCount = type.resultCount,
        },
        .range = kWasmNone,
        .fixups = kWasmNone,
        .elseBranch = kWasmNone,
    };
    // The function's label takes no parameters: they are its locals.
    body.type.params = nullptr;
    body.type.paramCount = 0;
    compiler.labels.push(body);
    // A function polls at its entry, where each call and tail call begins.
    compiler.safepoint(0);
    compiler.emit(WasmOpcode_Poll);
    uint32_t firstRange = module->catchRanges.count;
    while (!reader->failed() && compiler.labels.count != 0) {
        if (reader->atEnd()) {
            reader->fail("unexpected end of section or function");
            break;
        }
        compiler.instruction(reader->byte());
    }
    if (!reader->failed() && !reader->atEnd())
        reader->fail("operators remaining after end of function");
    for (uint32_t i = firstRange; i < module->catchRanges.count; ++i)
        module->catchRanges.data[i].limit = module->code.count;

    module->codes.last().frameSlots = compiler.maxTop;
    compiler.locals.reset();
    compiler.localSlots.reset();
    compiler.slots.reset();
    compiler.sources.reset();
    compiler.constants.reset();
    compiler.initialized.reset();
    compiler.inits.reset();
    compiler.stack.reset();
    compiler.labels.reset();
    compiler.fixups.reset();
    compiler.legacyClauses.reset();
    compiler.legacyRanges.reset();
    compiler.safepointScratch.reset();
    return !reader->failed();
}

} // namespace pr_impl
