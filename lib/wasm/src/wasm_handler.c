// The handlers of the instructions but the vector ones (wasm_simd.c): each either tail-calls the next instruction's
// handler or returns it to a loop.

#include "wasm/src/wasm_handler.h"

#include "pr/float.h"
#include "pr/integer.h"
#include "pr/mem.h"

#define HANDLER(name) WASM_HANDLER(name)

// Evaluates an allocation with the running call's frame published, so that a collection that it runs finds the frame.
#define AT_SAFEPOINT(result, allocation)   \
    do {                                   \
        thread->safepointFp = fp;          \
        thread->safepointIp = ip;          \
        result = (allocation);             \
        thread->safepointFp = NULL;        \
        thread->safepointIp = NULL;        \
    } while (0)

// Ends a call from outside the store.
HANDLER(Exit) {
    (void)ip;
    (void)fp;
    (void)thread;
    (void)memory;
    return NULL;
}

// Asks the call from outside to end suspended, with the frames that it has, once a host function asked to suspend it:
// the host function's values start at `values`, and its results take `results` slots.
#define SUSPEND(values, results)                         \
    do {                                                 \
        thread->suspending = false;                      \
        thread->suspendValues = (values);                \
        thread->suspendResults = (results);              \
        return wasmTrapped(thread, PrWasmTrap_Suspended); \
    } while (0)

// Counts down to the next question to the store's interrupt function, which a loop's start and a function's entry ask,
// so that code that never ends can be stopped. The function may collect, so the call's frame is published.
HANDLER(Poll) {
    if (--thread->pollCountdown != 0)
        NEXT();
    thread->pollCountdown = kWasmPollInterval;
    bool stop = false;
    if (thread->interruptFn != NULL)
        AT_SAFEPOINT(stop, thread->interruptFn(thread->heapContext));
    if (stop)
        TRAP(Interrupted);
    NEXT();
}

HANDLER(Unreachable) {
    (void)ip;
    (void)fp;
    (void)memory;
    TRAP(Unreachable);
}

// a: the distance to the target
HANDLER(Br) {
    DISPATCH(ip + (int32_t)ip->a);
}

// a: the distance to the target; b: the first value; c: where the values go; d: their count
HANDLER(BrCopy) {
    prMemMove(fp + ip->c, fp + ip->b, (size_t)ip->d * sizeof(uint64_t));
    DISPATCH(ip + (int32_t)ip->a);
}

// a: the distance to the target; b: the condition
HANDLER(BrUnless) {
    if (U32(ip->b) == 0)
        DISPATCH(ip + (int32_t)ip->a);
    NEXT();
}

HANDLER(BrIf) {
    if (U32(ip->b) != 0)
        DISPATCH(ip + (int32_t)ip->a);
    NEXT();
}

// a: the distance to the target; b: the reference
HANDLER(BrOnNull) {
    if (fp[ip->b] == 0)
        DISPATCH(ip + (int32_t)ip->a);
    NEXT();
}

HANDLER(BrOnNonNull) {
    if (fp[ip->b] != 0)
        DISPATCH(ip + (int32_t)ip->a);
    NEXT();
}

// a: the index; b: the count of targets before the default; c: the first value; d: the values' count. Each target
// follows as an instruction whose a is its distance from that instruction and b where the values go.
HANDLER(BrTable) {
    uint32_t index = U32(ip->a);
    const WasmOp* entry = ip + 1 + (index < ip->b ? index : ip->b);
    if (ip->d != 0 && entry->b != ip->c)
        prMemMove(fp + entry->b, fp + ip->c, (size_t)ip->d * sizeof(uint64_t));
    DISPATCH(entry + (int32_t)entry->a);
}

// ---------------------------------------------------------------------------------------------------------------------
// Exceptions

// Gives the exception that `thread` holds to a clause of `instance`'s handler at `index`, if one takes it: writes its
// values to the frame at `fp`, and returns where the clause continues, or null.
static const WasmOp* PR_NULLABLE catchIn(WasmThread* thread, const WasmInstanceData* instance, uint32_t index, uint64_t* fp) {
    const WasmCatchRange* range = &instance->ranges[index];
    const WasmException* exception = (const WasmException*)(uintptr_t)thread->exception;
    const WasmTypeDef* type = exception->tag->type;
    for (uint32_t c = 0; c < range->clauseCount; ++c) {
        const WasmCatchClause* clause = &instance->clauses[range->firstClause + c];
        bool tagged = clause->kind == WasmCatchKind_Catch || clause->kind == WasmCatchKind_CatchRef ||
            clause->kind == WasmCatchKind_LegacyCatch;
        if (tagged && instance->tags[clause->tag] != exception->tag)
            continue;
        uint64_t* at = fp + clause->slot;
        if (clause->kind == WasmCatchKind_LegacyCatch || clause->kind == WasmCatchKind_LegacyCatchAll)
            *at++ = thread->exception;
        if (tagged) {
            for (uint32_t i = 0; i < type->fieldCount; ++i) {
                at += wasmFieldReadSlots((const uint8_t*)exception + type->fields[i].offset, type->fields[i].size, at);
            }
        }
        if (clause->kind == WasmCatchKind_CatchRef || clause->kind == WasmCatchKind_CatchAllRef)
            *at = thread->exception;
        thread->exception = 0;
        return instance->code + clause->target;
    }
    return NULL;
}

// Finds the handler of the exception that `thread` holds that is innermost around `ip`, in the frame at `fp` of a call
// of the current instance, or else in its callers' frames, which it pops. Returns where the handler continues, with its
// frame in `*fp` and its instance current, or null, with the trap Exception, at a call from outside the store. A call
// in tail position starts from its caller, whose frame it took (`fromCaller`).
static const WasmOp* PR_NULLABLE unwind(WasmThread* thread, const WasmOp* ip, uint64_t** fp, bool fromCaller) {
    uint64_t* frame = *fp;
    for (;;) {
        const WasmInstanceData* instance = thread->instance;
        if (!fromCaller && instance->rangeCount != 0) {
            uint32_t op = (uint32_t)(ip - instance->code);
            // The ranges begin in order, so the last that begins at or before `op` and those before it, back to the
            // function's first, are the ones that may hold it, the innermost last.
            uint32_t low = 0;
            uint32_t high = instance->rangeCount;
            while (low < high) {
                uint32_t middle = (low + high) / 2;
                if (instance->ranges[middle].start <= op)
                    low = middle + 1;
                else
                    high = middle;
            }
            uint32_t deepest = kWasmNoDelegate;
            for (uint32_t i = low; i-- > 0 && instance->ranges[i].limit > op;) {
                const WasmCatchRange* range = &instance->ranges[i];
                if (range->label > deepest || op < range->start || op >= range->end)
                    continue;
                if (range->delegate != kWasmNoDelegate) {
                    deepest = range->delegate;
                    continue;
                }
                const WasmOp* landing = catchIn(thread, instance, i, frame);
                if (landing != NULL) {
                    *fp = frame;
                    return landing;
                }
            }
        }
        fromCaller = false;
        WasmFrame* record = &thread->frames[--thread->frameCount];
        if (record->fp == NULL) {
            thread->trap = PrWasmTrap_Exception;
            return NULL;
        }
        ip = record->returnIp - 1;
        frame = record->fp;
        thread->instance = record->instance;
    }
}

// Unwinds to the handler of the exception that the thread holds, from `ip` or from the caller.
#define THROW_FROM(fromCaller)                                              \
    do {                                                                    \
        const WasmOp* landing_ = unwind(thread, ip, &fp, (fromCaller));     \
        if (landing_ == NULL)                                               \
            return NULL;                                                    \
        RELOAD_MEMORY();                                                    \
        DISPATCH(landing_);                                                 \
    } while (0)

// Returns from the running function, whose results start at its frame's first slot, to its caller.
#define RETURN_TO_CALLER()                                         \
    do {                                                           \
        WasmFrame* frame = &thread->frames[--thread->frameCount];  \
        fp = frame->fp;                                            \
        thread->instance = frame->instance;                        \
        if (frame->instance != NULL)                               \
            RELOAD_MEMORY();                                       \
        DISPATCH(frame->returnIp);                                 \
    } while (0)

// The return of a host function that a call in tail position made: to the caller of the function that made it, whose
// frame's first slots hold the results.
HANDLER(TailReturn) {
    (void)ip;
    RETURN_TO_CALLER();
}

// A suspended call resumes at `ip`, where its host function's call returns to, with the results in place.
HANDLER(Resume) {
    RELOAD_MEMORY();
    DISPATCH(ip);
}

// A suspended call resumes with the exception that the thread holds, which its host function's call throws: `ip` is
// where the call returns to.
HANDLER(ResumeThrow) {
    RELOAD_MEMORY();
    if (ip == &wasmTailReturnOp)
        THROW_FROM(true);
    --ip;
    THROW_FROM(false);
}

// a: the first result; b: the results' count
HANDLER(Return) {
    if (ip->b != 0 && ip->a != 0)
        prMemMove(fp, fp + ip->a, (size_t)ip->b * sizeof(uint64_t));
    RETURN_TO_CALLER();
}

// Calls `callee`, whose arguments start at the slot `arguments`, and continues after `ip` once it returns.
#define CALL(callee, arguments)                                                                           \
    do {                                                                                                  \
        uint64_t* calleeFp = fp + (arguments);                                                            \
        if (thread->frameCount == thread->frameMax)                                                       \
            TRAP(Exhaustion);                                                                             \
        if ((callee)->code == NULL) {                                                                     \
            const WasmFuncType* type = (callee)->type;                                                    \
            uint32_t width = type->paramSlots > type->resultSlots ? type->paramSlots : type->resultSlots; \
            thread->top = calleeFp + width;                                                               \
            WasmFrame* record = &thread->frames[thread->frameCount++];                                    \
            record->returnIp = ip + 1;                                                                    \
            record->fp = fp;                                                                              \
            record->instance = thread->instance;                                                          \
            bool called = (callee)->hostFn((callee)->hostContext, (PrWasmFunction*)(callee),              \
                (PrWasmValue*)calleeFp);                                                                  \
            if (!called && thread->suspending)                                                            \
                SUSPEND(calleeFp, type->resultSlots);                                                     \
            --thread->frameCount;                                                                         \
            if (!called && thread->exception != 0)                                                        \
                THROW_FROM(false);                                                                        \
            if (!called)                                                                                  \
                TRAP(Host);                                                                               \
            RELOAD_MEMORY();                                                                              \
            NEXT();                                                                                       \
        }                                                                                                 \
        if (calleeFp + (callee)->frameSlots > thread->stackEnd)                                           \
            TRAP(Exhaustion);                                                                             \
        WasmFrame* frame = &thread->frames[thread->frameCount++];                                         \
        frame->returnIp = ip + 1;                                                                         \
        frame->fp = fp;                                                                                   \
        frame->instance = thread->instance;                                                               \
        prMemZero(calleeFp + (callee)->paramSlots, (size_t)(callee)->localSlots * sizeof(uint64_t));      \
        fp = calleeFp;                                                                                    \
        if ((callee)->instance != thread->instance) {                                                     \
            thread->instance = (callee)->instance;                                                        \
            RELOAD_MEMORY();                                                                              \
        }                                                                                                 \
        DISPATCH((callee)->code);                                                                         \
    } while (0)

// Calls `callee` in place of the running function, whose frame it takes: its arguments, which start at the slot
// `arguments`, move to the frame's first slot, and it returns to the running function's caller
// (wasm-core-2/#tail-calls), so that calls in tail position need no more frames.
#define TAIL_CALL(callee, arguments)                                                                      \
    do {                                                                                                  \
        const WasmFuncType* type = (callee)->type;                                   \
        if ((arguments) != 0 && type->paramSlots != 0)                                                    \
            prMemMove(fp, fp + (arguments), (size_t)type->paramSlots * sizeof(uint64_t));                 \
        if ((callee)->code == NULL) {                                                                     \
            uint32_t width = type->paramSlots > type->resultSlots ? type->paramSlots : type->resultSlots; \
            thread->top = fp + width;                                                                     \
            if (thread->frameCount == thread->frameMax)                                                   \
                TRAP(Exhaustion);                                                                         \
            /* A record of the call, which returns to the caller, so that the call can suspend. */        \
            thread->frames[thread->frameCount++] =                                                        \
                (WasmFrame){.returnIp = &wasmTailReturnOp, .fp = fp, .instance = thread->instance};       \
            bool called = (callee)->hostFn((callee)->hostContext, (PrWasmFunction*)(callee),              \
                (PrWasmValue*)fp);                                                                        \
            if (!called && thread->suspending)                                                            \
                SUSPEND(fp, type->resultSlots);                                                           \
            --thread->frameCount;                                                                         \
            if (!called && thread->exception != 0)                                                        \
                THROW_FROM(true);                                                                         \
            if (!called)                                                                                  \
                TRAP(Host);                                                                               \
            RETURN_TO_CALLER();                                                                           \
        }                                                                                                 \
        if (fp + (callee)->frameSlots > thread->stackEnd)                                                 \
            TRAP(Exhaustion);                                                                             \
        prMemZero(fp + (callee)->paramSlots, (size_t)(callee)->localSlots * sizeof(uint64_t));            \
        if ((callee)->instance != thread->instance) {                                                     \
            thread->instance = (callee)->instance;                                                        \
            RELOAD_MEMORY();                                                                              \
        }                                                                                                 \
        DISPATCH((callee)->code);                                                                         \
    } while (0)

// a: the function; b: the first argument
HANDLER(Call) {
    WasmFunction* callee = wasmInstanceOf(thread)->functions[ip->a];
    CALL(callee, ip->b);
}

HANDLER(ReturnCall) {
    WasmFunction* callee = wasmInstanceOf(thread)->functions[ip->a];
    TAIL_CALL(callee, ip->b);
}

// a: the reference to the function; b: the first argument
HANDLER(CallRef) {
    WasmFunction* callee = (WasmFunction*)(uintptr_t)fp[ip->a];
    if (callee == NULL)
        TRAP(NullReference);
    CALL(callee, ip->b);
}

HANDLER(ReturnCallRef) {
    WasmFunction* callee = (WasmFunction*)(uintptr_t)fp[ip->a];
    if (callee == NULL)
        TRAP(NullReference);
    TAIL_CALL(callee, ip->b);
}

// Reads the function of a table's element for call_indirect: `op`'s a is the type, c the element's index and d the
// table. Traps on an index past the table, a null element, or a function that is not of the type.
#define INDIRECT_CALLEE(callee, op)                                                              \
    do {                                                                                         \
        WasmInstanceData* instance_ = wasmInstanceOf(thread);                                        \
        WasmTable* table_ = instance_->tables[(op)->d];                                          \
        uint32_t index_ = U32((op)->c);                                                          \
        if (index_ >= table_->size)                                                              \
            TRAP(TableOutOfBounds);                                                              \
        callee = (WasmFunction*)table_->elements[index_];                                        \
        if (callee == NULL)                                                                      \
            TRAP(NullFunction);                                                                  \
        const WasmTypeDef* expected_ = instance_->types[(op)->a];                                \
        if (!wasmTypeIsSubtype(&callee->type->head, &expected_->function.head))                 \
            TRAP(SignatureMismatch);                                                             \
    } while (0)

// a: the type; b: the first argument; c: the element's index; d: the table
HANDLER(CallIndirect) {
    WasmFunction* callee = NULL;
    INDIRECT_CALLEE(callee, ip);
    CALL(callee, ip->b);
}

HANDLER(ReturnCallIndirect) {
    WasmFunction* callee = NULL;
    INDIRECT_CALLEE(callee, ip);
    TAIL_CALL(callee, ip->b);
}

// a: the destination; b: the source
HANDLER(Copy) {
    fp[ip->a] = fp[ip->b];
    NEXT();
}

// a: the first value and the result; b: the second value; c: the condition
HANDLER(Select) {
    if (U32(ip->c) == 0)
        fp[ip->a] = fp[ip->b];
    NEXT();
}

// a: the destination; c and d: the value
HANDLER(Const) {
    fp[ip->a] = IMM(ip);
    NEXT();
}

// a: the destination; b: the global
HANDLER(GlobalGet) {
    fp[ip->a] = wasmInstanceOf(thread)->globals[ip->b]->value;
    NEXT();
}

// a: the global; b: the source
HANDLER(GlobalSet) {
    WasmGlobal* global = wasmInstanceOf(thread)->globals[ip->a];
    global->value = fp[ip->b];
    wasmEntityWritten(thread, &global->entity);
    NEXT();
}

// The v128 forms: the value is two slots from the one named.
HANDLER(Copy128) {
    fp[ip->a] = fp[ip->b];
    fp[ip->a + 1] = fp[ip->b + 1];
    NEXT();
}

HANDLER(Select128) {
    if (U32(ip->c) == 0) {
        fp[ip->a] = fp[ip->b];
        fp[ip->a + 1] = fp[ip->b + 1];
    }
    NEXT();
}

// a: the destination; c and d: the low half, and the next instruction's c and d the high half
HANDLER(Const128) {
    fp[ip->a] = IMM(ip);
    fp[ip->a + 1] = IMM(ip + 1);
    DISPATCH(ip + 2);
}

HANDLER(GlobalGet128) {
    const WasmGlobal* global = wasmInstanceOf(thread)->globals[ip->b];
    fp[ip->a] = global->value;
    fp[ip->a + 1] = global->high;
    NEXT();
}

HANDLER(GlobalSet128) {
    WasmGlobal* global = wasmInstanceOf(thread)->globals[ip->a];
    global->value = fp[ip->b];
    global->high = fp[ip->b + 1];
    NEXT();
}

// a: the destination; b: the address; c and d: the offset
HANDLER(V128Load) {
    uint64_t address = (uint64_t)U32(ip->b) + IMM(ip);
    if (address + 16 > thread->memorySize)
        TRAP(MemoryOutOfBounds);
    prMemCopy(fp + ip->a, memory + address, 16);
    NEXT();
}

// a: the address; b: the value; c and d: the offset
HANDLER(V128Store) {
    uint64_t address = (uint64_t)U32(ip->a) + IMM(ip);
    if (address + 16 > thread->memorySize)
        TRAP(MemoryOutOfBounds);
    prMemCopy(memory + address, fp + ip->b, 16);
    NEXT();
}

// a: the destination; b: the address; c and d: the offset
#define LOAD(name, type, convert)                                     \
    HANDLER(name) {                                                   \
        uint64_t address = (uint64_t)U32(ip->b) + IMM(ip);            \
        if (address + sizeof(type) > thread->memorySize)              \
            TRAP(MemoryOutOfBounds);                                  \
        type value;                                                   \
        prMemCopy(&value, memory + address, sizeof(type));            \
        fp[ip->a] = convert;                                          \
        NEXT();                                                       \
    }

LOAD(I32Load, uint32_t, value)
LOAD(I64Load, uint64_t, value)
LOAD(I32Load8S, int8_t, (uint32_t)(int32_t)value)
LOAD(I32Load8U, uint8_t, value)
LOAD(I32Load16S, int16_t, (uint32_t)(int32_t)value)
LOAD(I32Load16U, uint16_t, value)
LOAD(I64Load8S, int8_t, (uint64_t)(int64_t)value)
LOAD(I64Load8U, uint8_t, value)
LOAD(I64Load16S, int16_t, (uint64_t)(int64_t)value)
LOAD(I64Load16U, uint16_t, value)
LOAD(I64Load32S, int32_t, (uint64_t)(int64_t)value)
LOAD(I64Load32U, uint32_t, value)

// a: the address; b: the value; c and d: the offset
#define STORE(name, type)                                             \
    HANDLER(name) {                                                   \
        uint64_t address = (uint64_t)U32(ip->a) + IMM(ip);            \
        if (address + sizeof(type) > thread->memorySize)              \
            TRAP(MemoryOutOfBounds);                                  \
        type value = (type)fp[ip->b];                                 \
        prMemCopy(memory + address, &value, sizeof(type));            \
        NEXT();                                                       \
    }

STORE(I32Store, uint32_t)
STORE(I64Store, uint64_t)
STORE(I32Store8, uint8_t)
STORE(I32Store16, uint16_t)
STORE(I64Store8, uint8_t)
STORE(I64Store16, uint16_t)
STORE(I64Store32, uint32_t)

// a: the destination
HANDLER(MemorySize) {
    fp[ip->a] = thread->memorySize / kPrWasmPageSize;
    NEXT();
}

// a: the pages to add, and the result
HANDLER(MemoryGrow) {
    int64_t old = wasmMemoryGrow(wasmInstanceOf(thread)->memory, U32(ip->a));
    fp[ip->a] = (uint32_t)old;
    RELOAD_MEMORY();
    NEXT();
}

// a: the destination; b: the byte; c: the count
HANDLER(MemoryFill) {
    uint64_t destination = U32(ip->a);
    uint64_t count = U32(ip->c);
    if (destination + count > thread->memorySize)
        TRAP(MemoryOutOfBounds);
    prMemFill(memory + destination, (uint8_t)fp[ip->b], (size_t)count);
    NEXT();
}

// a: the destination; b: the source; c: the count
HANDLER(MemoryCopy) {
    uint64_t destination = U32(ip->a);
    uint64_t source = U32(ip->b);
    uint64_t count = U32(ip->c);
    if (destination + count > thread->memorySize || source + count > thread->memorySize)
        TRAP(MemoryOutOfBounds);
    prMemMove(memory + destination, memory + source, (size_t)count);
    NEXT();
}

// a: the destination; b: the offset in the segment; c: the count; d: the data segment
HANDLER(MemoryInit) {
    const WasmData* data = &wasmInstanceOf(thread)->datas[ip->d];
    uint64_t destination = U32(ip->a);
    uint64_t source = U32(ip->b);
    uint64_t count = U32(ip->c);
    if (source + count > data->size || destination + count > thread->memorySize)
        TRAP(MemoryOutOfBounds);
    if (count != 0)
        prMemCopy(memory + destination, data->bytes + source, (size_t)count);
    NEXT();
}

// a: the data segment
HANDLER(DataDrop) {
    WasmData* data = &wasmInstanceOf(thread)->datas[ip->a];
    data->bytes = NULL;
    data->size = 0;
    NEXT();
}

// a: the index, and the result; c: the table
HANDLER(TableGet) {
    const WasmTable* table = wasmInstanceOf(thread)->tables[ip->c];
    uint32_t index = U32(ip->a);
    if (index >= table->size)
        TRAP(TableOutOfBounds);
    fp[ip->a] = table->elements[index];
    NEXT();
}

// a: the index; b: the value; c: the table
HANDLER(TableSet) {
    WasmTable* table = wasmInstanceOf(thread)->tables[ip->c];
    uint32_t index = U32(ip->a);
    if (index >= table->size)
        TRAP(TableOutOfBounds);
    table->elements[index] = (uintptr_t)fp[ip->b];
    wasmEntityWritten(thread, &table->entity);
    NEXT();
}

// a: the destination; b: the table
HANDLER(TableSize) {
    fp[ip->a] = wasmInstanceOf(thread)->tables[ip->b]->size;
    NEXT();
}

// a: the initial value, and the result; b: the count; c: the table
HANDLER(TableGrow) {
    WasmTable* table = wasmInstanceOf(thread)->tables[ip->c];
    int64_t old = wasmTableGrow(table, U32(ip->b), (uintptr_t)fp[ip->a]);
    wasmEntityWritten(thread, &table->entity);
    fp[ip->a] = (uint32_t)old;
    NEXT();
}

// a: the index; b: the value; c: the count; d: the table
HANDLER(TableFill) {
    WasmTable* table = wasmInstanceOf(thread)->tables[ip->d];
    uint64_t index = U32(ip->a);
    uint64_t count = U32(ip->c);
    if (index + count > table->size)
        TRAP(TableOutOfBounds);
    uintptr_t value = (uintptr_t)fp[ip->b];
    for (uint64_t i = 0; i < count; ++i)
        table->elements[index + i] = value;
    wasmEntityWritten(thread, &table->entity);
    NEXT();
}

// a: the destination; b: the source; c: the count; d: the destination table, and the source table above 16 bits
HANDLER(TableCopy) {
    WasmInstanceData* instance = wasmInstanceOf(thread);
    WasmTable* destinationTable = instance->tables[ip->d & 0xffff];
    const WasmTable* sourceTable = instance->tables[ip->d >> 16];
    uint64_t destination = U32(ip->a);
    uint64_t source = U32(ip->b);
    uint64_t count = U32(ip->c);
    if (destination + count > destinationTable->size || source + count > sourceTable->size)
        TRAP(TableOutOfBounds);
    if (count != 0)
        prMemMove(destinationTable->elements + destination, sourceTable->elements + source,
            (size_t)count * sizeof(uintptr_t));
    wasmEntityWritten(thread, &destinationTable->entity);
    NEXT();
}

// a: the destination; b: the offset in the segment; c: the count; d: the element segment, and the table above 16 bits
HANDLER(TableInit) {
    WasmInstanceData* instance = wasmInstanceOf(thread);
    const WasmElem* elem = &instance->elems[ip->d & 0xffff];
    WasmTable* table = instance->tables[ip->d >> 16];
    uint64_t destination = U32(ip->a);
    uint64_t source = U32(ip->b);
    uint64_t count = U32(ip->c);
    if (source + count > elem->count || destination + count > table->size)
        TRAP(TableOutOfBounds);
    if (count != 0)
        prMemCopy(table->elements + destination, elem->refs + source, (size_t)count * sizeof(uintptr_t));
    wasmEntityWritten(thread, &table->entity);
    NEXT();
}

// a: the element segment
HANDLER(ElemDrop) {
    WasmElem* elem = &wasmInstanceOf(thread)->elems[ip->a];
    elem->refs = NULL;
    elem->count = 0;
    NEXT();
}

// a: the destination; b: the reference
HANDLER(RefIsNull) {
    fp[ip->a] = (uint64_t)(fp[ip->b] == 0);
    NEXT();
}

// a: the destination; b: the function
HANDLER(RefFunc) {
    fp[ip->a] = (uintptr_t)wasmInstanceOf(thread)->functions[ip->b];
    NEXT();
}

// a: the first argument; b: the tag
HANDLER(Throw) {
    const WasmTag* tag = wasmInstanceOf(thread)->tags[ip->b];
    const WasmTypeDef* type = tag->type;
    uint8_t* exception = NULL;
    AT_SAFEPOINT(exception, (uint8_t*)wasmObjectAllocate(thread, type, type->size));
    if (exception == NULL)
        TRAP(AllocationTooLarge);
    ((WasmException*)(void*)exception)->tag = tag;
    const uint64_t* at = fp + ip->a;
    for (uint32_t i = 0; i < type->fieldCount; ++i) {
        at += wasmFieldWriteSlots(exception + type->fields[i].offset, type->fields[i].size, at);
    }
    thread->exception = (uintptr_t)exception;
    THROW_FROM(false);
}

// a: the exception's reference
HANDLER(ThrowRef) {
    if (fp[ip->a] == 0)
        TRAP(NullReference);
    thread->exception = fp[ip->a];
    THROW_FROM(false);
}

// a: the reference, which traps if it is null
HANDLER(RefAsNonNull) {
    (void)memory;
    if (fp[ip->a] == 0)
        TRAP(NullReference);
    NEXT();
}

// a: the first reference, and the result; b: the second
HANDLER(RefEq) {
    fp[ip->a] = (uint64_t)(fp[ip->a] == fp[ip->b]);
    NEXT();
}

// a: the reference, and the result; c and d: the cast target (wasmCastTarget)
HANDLER(RefTest) {
    fp[ip->a] = (uint64_t)wasmRefCastMatches(fp[ip->a], IMM(ip));
    NEXT();
}

HANDLER(RefCast) {
    (void)memory;
    if (!wasmRefCastMatches(fp[ip->a], IMM(ip)))
        TRAP(CastFailure);
    NEXT();
}

// a: the distance to the target; b: the reference; c and d: the cast target
HANDLER(BrOnCast) {
    if (wasmRefCastMatches(fp[ip->b], IMM(ip)))
        DISPATCH(ip + (int32_t)ip->a);
    NEXT();
}

HANDLER(BrOnCastFail) {
    if (!wasmRefCastMatches(fp[ip->b], IMM(ip)))
        DISPATCH(ip + (int32_t)ip->a);
    NEXT();
}

// a: the value, and the result. An i31 keeps the low 31 bits above a tag of 1.
HANDLER(RefI31) {
    fp[ip->a] = (uint64_t)(U32(ip->a) << 1 | 1);
    NEXT();
}

HANDLER(I31GetS) {
    (void)memory;
    uint64_t ref = fp[ip->a];
    if (ref == 0)
        TRAP(NullReference);
    fp[ip->a] = (uint32_t)((int32_t)(uint32_t)ref >> 1);
    NEXT();
}

HANDLER(I31GetU) {
    (void)memory;
    uint64_t ref = fp[ip->a];
    if (ref == 0)
        TRAP(NullReference);
    fp[ip->a] = (uint32_t)ref >> 1;
    NEXT();
}

// ---------------------------------------------------------------------------------------------------------------------
// Structs and arrays

#define OBJECT_BYTES(slot) ((uint8_t*)(uintptr_t)fp[slot])
#define ARRAY_OF(slot) ((WasmArray*)(uintptr_t)fp[slot])

// The write barrier, after a reference is stored into `object`.
#define WRITTEN(object)                                                                         \
    do {                                                                                        \
        if (thread->writtenFn != NULL)                                                          \
            thread->writtenFn(thread->heapContext, (PrWasmObject*)(void*)(object));             \
    } while (0)

// a: the first field's value, and the result; b: the type
HANDLER(StructNew) {
    const WasmTypeDef* type = wasmInstanceOf(thread)->types[ip->b];
    uint8_t* object = NULL;
    AT_SAFEPOINT(object, (uint8_t*)wasmObjectAllocate(thread, type, type->size));
    if (object == NULL)
        TRAP(AllocationTooLarge);
    uint64_t* at = fp + ip->a;
    for (uint32_t i = 0; i < type->fieldCount; ++i) {
        at += wasmFieldWriteSlots(object + type->fields[i].offset, type->fields[i].size, at);
    }
    fp[ip->a] = (uintptr_t)object;
    NEXT();
}

// a: the result; b: the type
HANDLER(StructNewDefault) {
    const WasmTypeDef* type = wasmInstanceOf(thread)->types[ip->b];
    WasmObject* object = NULL;
    AT_SAFEPOINT(object, wasmObjectAllocate(thread, type, type->size));
    if (object == NULL)
        TRAP(AllocationTooLarge);
    fp[ip->a] = (uintptr_t)object;
    NEXT();
}

// a: the reference, and the result; b: the field's offset
#define STRUCT_GET(name, size, convert)                       \
    HANDLER(name) {                                           \
        const uint8_t* object = OBJECT_BYTES(ip->a);          \
        if (object == NULL)                                   \
            TRAP(NullReference);                              \
        uint64_t raw = wasmFieldRead(object + ip->b, size);   \
        fp[ip->a] = convert;                                  \
        NEXT();                                               \
    }

STRUCT_GET(StructGet8S, 1, (uint32_t)(int32_t)(int8_t)raw)
STRUCT_GET(StructGet8U, 1, raw)
STRUCT_GET(StructGet16S, 2, (uint32_t)(int32_t)(int16_t)raw)
STRUCT_GET(StructGet16U, 2, raw)
STRUCT_GET(StructGet32, 4, raw)
STRUCT_GET(StructGet64, 8, raw)

HANDLER(StructGet128) {
    const uint8_t* object = OBJECT_BYTES(ip->a);
    if (object == NULL)
        TRAP(NullReference);
    prMemCopy(fp + ip->a, object + ip->b, 16);
    NEXT();
}

// a: the reference; b: the value; c: the field's offset
#define STRUCT_SET(name, size)                                \
    HANDLER(name) {                                           \
        uint8_t* object = OBJECT_BYTES(ip->a);                \
        if (object == NULL)                                   \
            TRAP(NullReference);                              \
        wasmFieldWrite(object + ip->c, size, fp[ip->b]);      \
        NEXT();                                               \
    }

STRUCT_SET(StructSet8, 1)
STRUCT_SET(StructSet16, 2)
STRUCT_SET(StructSet32, 4)
STRUCT_SET(StructSet64, 8)

HANDLER(StructSet128) {
    uint8_t* object = OBJECT_BYTES(ip->a);
    if (object == NULL)
        TRAP(NullReference);
    prMemCopy(object + ip->c, fp + ip->b, 16);
    NEXT();
}

// A field that holds a reference, which the write barrier tells of.
HANDLER(StructSetRef) {
    uint8_t* object = OBJECT_BYTES(ip->a);
    if (object == NULL)
        TRAP(NullReference);
    wasmFieldWrite(object + ip->c, 8, fp[ip->b]);
    WRITTEN(object);
    NEXT();
}

// Fills `count` elements of `size` bytes from `at` with the value of the slots at `value`.
static void fillElements(uint8_t* at, uint32_t size, uint64_t count, const uint64_t* value) {
    if (value[0] == 0 && (size != 16 || value[1] == 0)) {
        prMemZero(at, (size_t)(count * size));
        return;
    }
    for (uint64_t i = 0; i < count; ++i)
        wasmFieldWriteSlots(at + i * size, size, value);
}

// a: the initial value, and the result, and the length after it; b: the type
HANDLER(ArrayNew) {
    const WasmTypeDef* type = wasmInstanceOf(thread)->types[ip->b];
    uint32_t length = U32(ip->a + wasmFieldSlots(type->fields[0].size));
    WasmArray* array = NULL;
    AT_SAFEPOINT(array, wasmArrayAllocate(thread, type, length));
    if (array == NULL)
        TRAP(AllocationTooLarge);
    fillElements(WASM_ARRAY_ELEMENTS(array), type->fields[0].size, length, fp + ip->a);
    fp[ip->a] = (uintptr_t)array;
    NEXT();
}

// a: the length, and the result; b: the type
HANDLER(ArrayNewDefault) {
    const WasmTypeDef* type = wasmInstanceOf(thread)->types[ip->b];
    WasmArray* array = NULL;
    AT_SAFEPOINT(array, wasmArrayAllocate(thread, type, U32(ip->a)));
    if (array == NULL)
        TRAP(AllocationTooLarge);
    fp[ip->a] = (uintptr_t)array;
    NEXT();
}

// a: the first element's value, and the result; b: the type; c: the count
HANDLER(ArrayNewFixed) {
    const WasmTypeDef* type = wasmInstanceOf(thread)->types[ip->b];
    WasmArray* array = NULL;
    AT_SAFEPOINT(array, wasmArrayAllocate(thread, type, ip->c));
    if (array == NULL)
        TRAP(AllocationTooLarge);
    uint32_t size = type->fields[0].size;
    for (uint32_t i = 0; i < ip->c; ++i)
        wasmFieldWriteSlots(WASM_ARRAY_ELEMENTS(array) + (size_t)i * size, size, fp + ip->a + i * wasmFieldSlots(size));
    fp[ip->a] = (uintptr_t)array;
    NEXT();
}

// a: the segment's offset, and the result, and a + 1 the length; b: the type; c: the data segment
HANDLER(ArrayNewData) {
    WasmInstanceData* instance = wasmInstanceOf(thread);
    const WasmTypeDef* type = instance->types[ip->b];
    const WasmData* data = &instance->datas[ip->c];
    uint64_t offset = U32(ip->a);
    uint32_t length = U32(ip->a + 1);
    uint64_t bytes = (uint64_t)length * type->fields[0].size;
    if (offset + bytes > data->size)
        TRAP(MemoryOutOfBounds);
    WasmArray* array = NULL;
    AT_SAFEPOINT(array, wasmArrayAllocate(thread, type, length));
    if (array == NULL)
        TRAP(AllocationTooLarge);
    if (bytes != 0)
        prMemCopy(WASM_ARRAY_ELEMENTS(array), data->bytes + offset, (size_t)bytes);
    fp[ip->a] = (uintptr_t)array;
    NEXT();
}

// a: the segment's offset, and the result, and a + 1 the length; b: the type; c: the element segment
HANDLER(ArrayNewElem) {
    WasmInstanceData* instance = wasmInstanceOf(thread);
    const WasmTypeDef* type = instance->types[ip->b];
    const WasmElem* elem = &instance->elems[ip->c];
    uint64_t offset = U32(ip->a);
    uint32_t length = U32(ip->a + 1);
    if (offset + length > elem->count)
        TRAP(TableOutOfBounds);
    WasmArray* array = NULL;
    AT_SAFEPOINT(array, wasmArrayAllocate(thread, type, length));
    if (array == NULL)
        TRAP(AllocationTooLarge);
    for (uint32_t i = 0; i < length; ++i)
        wasmFieldWrite(WASM_ARRAY_ELEMENTS(array) + (size_t)i * 8, 8, elem->refs[offset + i]);
    fp[ip->a] = (uintptr_t)array;
    NEXT();
}

// a: the reference, and the result, and a + 1 the index
#define ARRAY_GET(name, size, convert)                                             \
    HANDLER(name) {                                                                \
        WasmArray* array = ARRAY_OF(ip->a);                                        \
        if (array == NULL)                                                         \
            TRAP(NullReference);                                                   \
        uint32_t index = U32(ip->a + 1);                                           \
        if (index >= array->length)                                                \
            TRAP(ArrayOutOfBounds);                                                \
        uint64_t raw = wasmFieldRead(WASM_ARRAY_ELEMENTS(array) + (size_t)index * size, size); \
        fp[ip->a] = convert;                                                       \
        NEXT();                                                                    \
    }

ARRAY_GET(ArrayGet8S, 1, (uint32_t)(int32_t)(int8_t)raw)
ARRAY_GET(ArrayGet8U, 1, raw)
ARRAY_GET(ArrayGet16S, 2, (uint32_t)(int32_t)(int16_t)raw)
ARRAY_GET(ArrayGet16U, 2, raw)
ARRAY_GET(ArrayGet32, 4, raw)
ARRAY_GET(ArrayGet64, 8, raw)

HANDLER(ArrayGet128) {
    WasmArray* array = ARRAY_OF(ip->a);
    if (array == NULL)
        TRAP(NullReference);
    uint32_t index = U32(ip->a + 1);
    if (index >= array->length)
        TRAP(ArrayOutOfBounds);
    prMemCopy(fp + ip->a, WASM_ARRAY_ELEMENTS(array) + (size_t)index * 16, 16);
    NEXT();
}

// a: the reference, a + 1 the index, and a + 2 the value
#define ARRAY_SET(name, size)                                                      \
    HANDLER(name) {                                                                \
        WasmArray* array = ARRAY_OF(ip->a);                                        \
        if (array == NULL)                                                         \
            TRAP(NullReference);                                                   \
        uint32_t index = U32(ip->a + 1);                                           \
        if (index >= array->length)                                                \
            TRAP(ArrayOutOfBounds);                                                \
        wasmFieldWrite(WASM_ARRAY_ELEMENTS(array) + (size_t)index * size, size, fp[ip->a + 2]); \
        NEXT();                                                                    \
    }

ARRAY_SET(ArraySet8, 1)
ARRAY_SET(ArraySet16, 2)
ARRAY_SET(ArraySet32, 4)
ARRAY_SET(ArraySet64, 8)

HANDLER(ArraySet128) {
    WasmArray* array = ARRAY_OF(ip->a);
    if (array == NULL)
        TRAP(NullReference);
    uint32_t index = U32(ip->a + 1);
    if (index >= array->length)
        TRAP(ArrayOutOfBounds);
    prMemCopy(WASM_ARRAY_ELEMENTS(array) + (size_t)index * 16, fp + ip->a + 2, 16);
    NEXT();
}

// An element that holds a reference, which the write barrier tells of.
HANDLER(ArraySetRef) {
    WasmArray* array = ARRAY_OF(ip->a);
    if (array == NULL)
        TRAP(NullReference);
    uint32_t index = U32(ip->a + 1);
    if (index >= array->length)
        TRAP(ArrayOutOfBounds);
    wasmFieldWrite(WASM_ARRAY_ELEMENTS(array) + (size_t)index * 8, 8, fp[ip->a + 2]);
    WRITTEN(array);
    NEXT();
}

// a: the reference, and the result
HANDLER(ArrayLen) {
    const WasmArray* array = ARRAY_OF(ip->a);
    if (array == NULL)
        TRAP(NullReference);
    fp[ip->a] = array->length;
    NEXT();
}

// a: the reference, a + 1 the offset, a + 2 the value and the count after it; b: the element's size; c: 1 if the
// element is traced, which the write barrier tells of
HANDLER(ArrayFill) {
    WasmArray* array = ARRAY_OF(ip->a);
    if (array == NULL)
        TRAP(NullReference);
    uint64_t offset = U32(ip->a + 1);
    uint64_t count = U32(ip->a + 2 + wasmFieldSlots(ip->b));
    if (offset + count > array->length)
        TRAP(ArrayOutOfBounds);
    fillElements(WASM_ARRAY_ELEMENTS(array) + offset * ip->b, ip->b, count, fp + ip->a + 2);
    if (ip->c != 0 && count != 0)
        WRITTEN(array);
    NEXT();
}

// a: the destination, a + 1 its offset, a + 2 the source, a + 3 its offset and a + 4 the count; b: the element's size;
// c: 1 if the element is traced
HANDLER(ArrayCopy) {
    WasmArray* destination = ARRAY_OF(ip->a);
    WasmArray* source = ARRAY_OF(ip->a + 2);
    if (destination == NULL || source == NULL)
        TRAP(NullReference);
    uint64_t to = U32(ip->a + 1);
    uint64_t from = U32(ip->a + 3);
    uint64_t count = U32(ip->a + 4);
    if (to + count > destination->length || from + count > source->length)
        TRAP(ArrayOutOfBounds);
    if (count != 0)
        prMemMove(WASM_ARRAY_ELEMENTS(destination) + to * ip->b, WASM_ARRAY_ELEMENTS(source) + from * ip->b,
            (size_t)(count * ip->b));
    if (ip->c != 0 && count != 0)
        WRITTEN(destination);
    NEXT();
}

// a: the reference, a + 1 its offset, a + 2 the segment's offset and a + 3 the count; b: the element's size; c: the
// data segment
HANDLER(ArrayInitData) {
    WasmArray* array = ARRAY_OF(ip->a);
    if (array == NULL)
        TRAP(NullReference);
    const WasmData* data = &wasmInstanceOf(thread)->datas[ip->c];
    uint64_t to = U32(ip->a + 1);
    uint64_t from = U32(ip->a + 2);
    uint64_t count = U32(ip->a + 3);
    if (to + count > array->length)
        TRAP(ArrayOutOfBounds);
    if (from + count * ip->b > data->size)
        TRAP(MemoryOutOfBounds);
    if (count != 0)
        prMemCopy(WASM_ARRAY_ELEMENTS(array) + to * ip->b, data->bytes + from, (size_t)(count * ip->b));
    NEXT();
}

// a: the reference, a + 1 its offset, a + 2 the segment's offset and a + 3 the count; c: the element segment; d: 1 if
// the element is traced
HANDLER(ArrayInitElem) {
    WasmArray* array = ARRAY_OF(ip->a);
    if (array == NULL)
        TRAP(NullReference);
    const WasmElem* elem = &wasmInstanceOf(thread)->elems[ip->c];
    uint64_t to = U32(ip->a + 1);
    uint64_t from = U32(ip->a + 2);
    uint64_t count = U32(ip->a + 3);
    if (to + count > array->length)
        TRAP(ArrayOutOfBounds);
    if (from + count > elem->count)
        TRAP(TableOutOfBounds);
    for (uint64_t i = 0; i < count; ++i)
        wasmFieldWrite(WASM_ARRAY_ELEMENTS(array) + (to + i) * 8, 8, elem->refs[from + i]);
    if (ip->d != 0 && count != 0)
        WRITTEN(array);
    NEXT();
}

// Operators: a is the destination, and b and c the operands.
#define UNARY(name, type, read, expr, write) \
    HANDLER(name) {                          \
        type x = read(fp[ip->b]);            \
        fp[ip->a] = write(expr);             \
        NEXT();                              \
    }

// A binary operator, and its immediate form, whose second operand is the instruction's c and d.
#define BINARY(name, type, read, expr, write) \
    HANDLER(name) {                           \
        type x = read(fp[ip->b]);             \
        type y = read(fp[ip->c]);             \
        fp[ip->a] = write(expr);              \
        NEXT();                               \
    }                                         \
    HANDLER(name##Imm) {                      \
        type x = read(fp[ip->b]);             \
        type y = read(IMM(ip));               \
        fp[ip->a] = write(expr);              \
        NEXT();                               \
    }

#define READ_U32(slot) ((uint32_t)(slot))
#define READ_S32(slot) ((int32_t)(uint32_t)(slot))
#define READ_U64(slot) (slot)
#define READ_S64(slot) ((int64_t)(slot))
#define WRITE_U32(value) ((uint64_t)(uint32_t)(value))
#define WRITE_U64(value) ((uint64_t)(value))
#define WRITE_BOOL(value) ((uint64_t)((value) ? 1 : 0))

UNARY(I32Eqz, uint32_t, READ_U32, x == 0, WRITE_BOOL)
BINARY(I32Eq, uint32_t, READ_U32, x == y, WRITE_BOOL)
BINARY(I32Ne, uint32_t, READ_U32, x != y, WRITE_BOOL)
BINARY(I32LtS, int32_t, READ_S32, x < y, WRITE_BOOL)
BINARY(I32LtU, uint32_t, READ_U32, x < y, WRITE_BOOL)
BINARY(I32GtS, int32_t, READ_S32, x > y, WRITE_BOOL)
BINARY(I32GtU, uint32_t, READ_U32, x > y, WRITE_BOOL)
BINARY(I32LeS, int32_t, READ_S32, x <= y, WRITE_BOOL)
BINARY(I32LeU, uint32_t, READ_U32, x <= y, WRITE_BOOL)
BINARY(I32GeS, int32_t, READ_S32, x >= y, WRITE_BOOL)
BINARY(I32GeU, uint32_t, READ_U32, x >= y, WRITE_BOOL)

// The branches on an i32 comparison, which fuse it with the br_if or the if that takes its result: a is the distance to
// the target, b the first operand, and c the second, or c and d an immediate.
#define BRANCH_ON(name, type, read, relation)                         \
    HANDLER(BrIf##name) {                                             \
        if ((type)read(fp[ip->b]) relation (type)read(fp[ip->c]))     \
            DISPATCH(ip + (int32_t)ip->a);                            \
        NEXT();                                                       \
    }                                                                 \
    HANDLER(BrIf##name##Imm) {                                        \
        if ((type)read(fp[ip->b]) relation (type)read(IMM(ip)))       \
            DISPATCH(ip + (int32_t)ip->a);                            \
        NEXT();                                                       \
    }                                                                 \
    HANDLER(BrUnless##name) {                                         \
        if (!((type)read(fp[ip->b]) relation (type)read(fp[ip->c])))  \
            DISPATCH(ip + (int32_t)ip->a);                            \
        NEXT();                                                       \
    }                                                                 \
    HANDLER(BrUnless##name##Imm) {                                    \
        if (!((type)read(fp[ip->b]) relation (type)read(IMM(ip))))    \
            DISPATCH(ip + (int32_t)ip->a);                            \
        NEXT();                                                       \
    }

BRANCH_ON(I32Eq, uint32_t, READ_U32, ==)
BRANCH_ON(I32Ne, uint32_t, READ_U32, !=)
BRANCH_ON(I32LtS, int32_t, READ_S32, <)
BRANCH_ON(I32LtU, uint32_t, READ_U32, <)
BRANCH_ON(I32GtS, int32_t, READ_S32, >)
BRANCH_ON(I32GtU, uint32_t, READ_U32, >)
BRANCH_ON(I32LeS, int32_t, READ_S32, <=)
BRANCH_ON(I32LeU, uint32_t, READ_U32, <=)
BRANCH_ON(I32GeS, int32_t, READ_S32, >=)
BRANCH_ON(I32GeU, uint32_t, READ_U32, >=)

UNARY(I64Eqz, uint64_t, READ_U64, x == 0, WRITE_BOOL)
BINARY(I64Eq, uint64_t, READ_U64, x == y, WRITE_BOOL)
BINARY(I64Ne, uint64_t, READ_U64, x != y, WRITE_BOOL)
BINARY(I64LtS, int64_t, READ_S64, x < y, WRITE_BOOL)
BINARY(I64LtU, uint64_t, READ_U64, x < y, WRITE_BOOL)
BINARY(I64GtS, int64_t, READ_S64, x > y, WRITE_BOOL)
BINARY(I64GtU, uint64_t, READ_U64, x > y, WRITE_BOOL)
BINARY(I64LeS, int64_t, READ_S64, x <= y, WRITE_BOOL)
BINARY(I64LeU, uint64_t, READ_U64, x <= y, WRITE_BOOL)
BINARY(I64GeS, int64_t, READ_S64, x >= y, WRITE_BOOL)
BINARY(I64GeU, uint64_t, READ_U64, x >= y, WRITE_BOOL)

BINARY(F32Eq, float, wasmF32Of, x == y, WRITE_BOOL)
BINARY(F32Ne, float, wasmF32Of, x != y, WRITE_BOOL)
BINARY(F32Lt, float, wasmF32Of, x < y, WRITE_BOOL)
BINARY(F32Gt, float, wasmF32Of, x > y, WRITE_BOOL)
BINARY(F32Le, float, wasmF32Of, x <= y, WRITE_BOOL)
BINARY(F32Ge, float, wasmF32Of, x >= y, WRITE_BOOL)

BINARY(F64Eq, double, wasmF64Of, x == y, WRITE_BOOL)
BINARY(F64Ne, double, wasmF64Of, x != y, WRITE_BOOL)
BINARY(F64Lt, double, wasmF64Of, x < y, WRITE_BOOL)
BINARY(F64Gt, double, wasmF64Of, x > y, WRITE_BOOL)
BINARY(F64Le, double, wasmF64Of, x <= y, WRITE_BOOL)
BINARY(F64Ge, double, wasmF64Of, x >= y, WRITE_BOOL)

UNARY(I32Clz, uint32_t, READ_U32, wasmClz32(x), WRITE_U32)
UNARY(I32Ctz, uint32_t, READ_U32, wasmCtz32(x), WRITE_U32)
UNARY(I32Popcnt, uint32_t, READ_U32, wasmPopcount64(x), WRITE_U32)
BINARY(I32Add, uint32_t, READ_U32, x + y, WRITE_U32)
BINARY(I32Sub, uint32_t, READ_U32, x - y, WRITE_U32)
BINARY(I32Mul, uint32_t, READ_U32, x * y, WRITE_U32)
BINARY(I32And, uint32_t, READ_U32, x & y, WRITE_U32)
BINARY(I32Or, uint32_t, READ_U32, x | y, WRITE_U32)
BINARY(I32Xor, uint32_t, READ_U32, x ^ y, WRITE_U32)
BINARY(I32Shl, uint32_t, READ_U32, x << (y & 31), WRITE_U32)
BINARY(I32ShrS, int32_t, READ_S32, x >> (y & 31), WRITE_U32)
BINARY(I32ShrU, uint32_t, READ_U32, x >> (y & 31), WRITE_U32)
BINARY(I32Rotl, uint32_t, READ_U32, wasmRotl32(x, y), WRITE_U32)
BINARY(I32Rotr, uint32_t, READ_U32, wasmRotr32(x, y), WRITE_U32)

HANDLER(I32DivS) {
    int32_t x = S32(ip->b);
    int32_t y = S32(ip->c);
    if (y == 0)
        TRAP(DivideByZero);
    if (x == INT32_MIN && y == -1)
        TRAP(IntegerOverflow);
    fp[ip->a] = (uint32_t)(x / y);
    NEXT();
}

HANDLER(I32DivU) {
    uint32_t y = U32(ip->c);
    if (y == 0)
        TRAP(DivideByZero);
    fp[ip->a] = U32(ip->b) / y;
    NEXT();
}

HANDLER(I32RemS) {
    int32_t x = S32(ip->b);
    int32_t y = S32(ip->c);
    if (y == 0)
        TRAP(DivideByZero);
    fp[ip->a] = y == -1 ? 0 : (uint32_t)(x % y);
    NEXT();
}

HANDLER(I32RemU) {
    uint32_t y = U32(ip->c);
    if (y == 0)
        TRAP(DivideByZero);
    fp[ip->a] = U32(ip->b) % y;
    NEXT();
}

UNARY(I64Clz, uint64_t, READ_U64, wasmClz64(x), WRITE_U64)
UNARY(I64Ctz, uint64_t, READ_U64, wasmCtz64(x), WRITE_U64)
UNARY(I64Popcnt, uint64_t, READ_U64, wasmPopcount64(x), WRITE_U64)
BINARY(I64Add, uint64_t, READ_U64, x + y, WRITE_U64)
BINARY(I64Sub, uint64_t, READ_U64, x - y, WRITE_U64)
BINARY(I64Mul, uint64_t, READ_U64, x * y, WRITE_U64)
BINARY(I64And, uint64_t, READ_U64, x & y, WRITE_U64)
BINARY(I64Or, uint64_t, READ_U64, x | y, WRITE_U64)
BINARY(I64Xor, uint64_t, READ_U64, x ^ y, WRITE_U64)
BINARY(I64Shl, uint64_t, READ_U64, x << (y & 63), WRITE_U64)
BINARY(I64ShrS, int64_t, READ_S64, x >> (y & 63), WRITE_U64)
BINARY(I64ShrU, uint64_t, READ_U64, x >> (y & 63), WRITE_U64)
BINARY(I64Rotl, uint64_t, READ_U64, wasmRotl64(x, y), WRITE_U64)
BINARY(I64Rotr, uint64_t, READ_U64, wasmRotr64(x, y), WRITE_U64)

HANDLER(I64DivS) {
    int64_t x = S64(ip->b);
    int64_t y = S64(ip->c);
    if (y == 0)
        TRAP(DivideByZero);
    if (x == INT64_MIN && y == -1)
        TRAP(IntegerOverflow);
    fp[ip->a] = (uint64_t)(x / y);
    NEXT();
}

HANDLER(I64DivU) {
    uint64_t y = fp[ip->c];
    if (y == 0)
        TRAP(DivideByZero);
    fp[ip->a] = fp[ip->b] / y;
    NEXT();
}

HANDLER(I64RemS) {
    int64_t x = S64(ip->b);
    int64_t y = S64(ip->c);
    if (y == 0)
        TRAP(DivideByZero);
    fp[ip->a] = y == -1 ? 0 : (uint64_t)(x % y);
    NEXT();
}

HANDLER(I64RemU) {
    uint64_t y = fp[ip->c];
    if (y == 0)
        TRAP(DivideByZero);
    fp[ip->a] = fp[ip->b] % y;
    NEXT();
}

UNARY(F32Abs, uint64_t, READ_U64, x & ~WASM_F32_SIGN, WRITE_U64)
UNARY(F32Neg, uint64_t, READ_U64, x ^ WASM_F32_SIGN, WRITE_U64)
UNARY(F32Ceil, float, wasmF32Of, wasmCeilF32(x), wasmF32Slot)
UNARY(F32Floor, float, wasmF32Of, wasmFloorF32(x), wasmF32Slot)
UNARY(F32Trunc, float, wasmF32Of, wasmTruncF32(x), wasmF32Slot)
UNARY(F32Nearest, float, wasmF32Of, wasmNearestF32(x), wasmF32Slot)
UNARY(F32Sqrt, float, wasmF32Of, prF32Sqrt(x), wasmF32Slot)
BINARY(F32Add, float, wasmF32Of, x + y, wasmF32Slot)
BINARY(F32Sub, float, wasmF32Of, x - y, wasmF32Slot)
BINARY(F32Mul, float, wasmF32Of, x * y, wasmF32Slot)
BINARY(F32Div, float, wasmF32Of, x / y, wasmF32Slot)
BINARY(F32Min, float, wasmF32Of, wasmMinF32(x, y), wasmF32Slot)
BINARY(F32Max, float, wasmF32Of, wasmMaxF32(x, y), wasmF32Slot)
BINARY(F32Copysign, uint64_t, READ_U64, (x & ~WASM_F32_SIGN) | (y & WASM_F32_SIGN), WRITE_U64)

UNARY(F64Abs, uint64_t, READ_U64, x & ~WASM_F64_SIGN, WRITE_U64)
UNARY(F64Neg, uint64_t, READ_U64, x ^ WASM_F64_SIGN, WRITE_U64)
UNARY(F64Ceil, double, wasmF64Of, prF64Ceil(x), wasmF64Slot)
UNARY(F64Floor, double, wasmF64Of, prF64Floor(x), wasmF64Slot)
UNARY(F64Trunc, double, wasmF64Of, prF64Trunc(x), wasmF64Slot)
UNARY(F64Nearest, double, wasmF64Of, wasmNearestF64(x), wasmF64Slot)
UNARY(F64Sqrt, double, wasmF64Of, prF64Sqrt(x), wasmF64Slot)
BINARY(F64Add, double, wasmF64Of, x + y, wasmF64Slot)
BINARY(F64Sub, double, wasmF64Of, x - y, wasmF64Slot)
BINARY(F64Mul, double, wasmF64Of, x * y, wasmF64Slot)
BINARY(F64Div, double, wasmF64Of, x / y, wasmF64Slot)
BINARY(F64Min, double, wasmF64Of, wasmMinF64(x, y), wasmF64Slot)
BINARY(F64Max, double, wasmF64Of, wasmMaxF64(x, y), wasmF64Slot)
BINARY(F64Copysign, uint64_t, READ_U64, (x & ~WASM_F64_SIGN) | (y & WASM_F64_SIGN), WRITE_U64)

UNARY(I32WrapI64, uint64_t, READ_U64, x, WRITE_U32)
UNARY(I64ExtendI32S, int32_t, READ_S32, (int64_t)x, WRITE_U64)
UNARY(I64ExtendI32U, uint32_t, READ_U32, x, WRITE_U64)
UNARY(F32ConvertI32S, int32_t, READ_S32, (float)x, wasmF32Slot)
UNARY(F32ConvertI32U, uint32_t, READ_U32, (float)x, wasmF32Slot)
UNARY(F32ConvertI64S, int64_t, READ_S64, (float)x, wasmF32Slot)
UNARY(F32ConvertI64U, uint64_t, READ_U64, (float)x, wasmF32Slot)
UNARY(F32DemoteF64, double, wasmF64Of, (float)x, wasmF32Slot)
UNARY(F64ConvertI32S, int32_t, READ_S32, (double)x, wasmF64Slot)
UNARY(F64ConvertI32U, uint32_t, READ_U32, (double)x, wasmF64Slot)
UNARY(F64ConvertI64S, int64_t, READ_S64, (double)x, wasmF64Slot)
UNARY(F64ConvertI64U, uint64_t, READ_U64, (double)x, wasmF64Slot)
UNARY(F64PromoteF32, float, wasmF32Of, (double)x, wasmF64Slot)
UNARY(I32Extend8S, uint32_t, READ_U32, (int32_t)(int8_t)x, WRITE_U32)
UNARY(I32Extend16S, uint32_t, READ_U32, (int32_t)(int16_t)x, WRITE_U32)
UNARY(I64Extend8S, uint64_t, READ_U64, (int64_t)(int8_t)x, WRITE_U64)
UNARY(I64Extend16S, uint64_t, READ_U64, (int64_t)(int16_t)x, WRITE_U64)
UNARY(I64Extend32S, uint64_t, READ_U64, (int64_t)(int32_t)x, WRITE_U64)

// Truncations to integers. A value in the open range (low, high) converts. Outside it, a trapping truncation traps and
// a saturating one clamps, and NaN traps or becomes zero.
#define TRUNCATE(name, type, read, result, low, high, write)    \
    HANDLER(name) {                                             \
        type x = read(fp[ip->b]);                               \
        if (x != x)                                             \
            TRAP(InvalidConversion);                            \
        if (!(x > (low) && x < (high)))                         \
            TRAP(IntegerOverflow);                              \
        fp[ip->a] = write((result)x);                           \
        NEXT();                                                 \
    }

#define SATURATE(name, type, read, result, low, high, min, max, write) \
    HANDLER(name) {                                                    \
        type x = read(fp[ip->b]);                                      \
        result value;                                                  \
        if (x != x)                                                    \
            value = 0;                                                 \
        else if (!(x > (low)))                                         \
            value = (min);                                             \
        else if (!(x < (high)))                                        \
            value = (max);                                             \
        else                                                           \
            value = (result)x;                                         \
        fp[ip->a] = write(value);                                      \
        NEXT();                                                        \
    }

TRUNCATE(I32TruncF32S, float, wasmF32Of, int32_t, -2147483904.0f, 2147483648.0f, WRITE_U32)
TRUNCATE(I32TruncF32U, float, wasmF32Of, uint32_t, -1.0f, 4294967296.0f, WRITE_U32)
TRUNCATE(I32TruncF64S, double, wasmF64Of, int32_t, -2147483649.0, 2147483648.0, WRITE_U32)
TRUNCATE(I32TruncF64U, double, wasmF64Of, uint32_t, -1.0, 4294967296.0, WRITE_U32)
TRUNCATE(I64TruncF32S, float, wasmF32Of, int64_t, -9223373136366403584.0f, 9223372036854775808.0f, WRITE_U64)
TRUNCATE(I64TruncF32U, float, wasmF32Of, uint64_t, -1.0f, 18446744073709551616.0f, WRITE_U64)
TRUNCATE(I64TruncF64S, double, wasmF64Of, int64_t, -9223372036854777856.0, 9223372036854775808.0, WRITE_U64)
TRUNCATE(I64TruncF64U, double, wasmF64Of, uint64_t, -1.0, 18446744073709551616.0, WRITE_U64)

SATURATE(I32TruncSatF32S, float, wasmF32Of, int32_t, -2147483904.0f, 2147483648.0f, INT32_MIN, INT32_MAX, WRITE_U32)
SATURATE(I32TruncSatF32U, float, wasmF32Of, uint32_t, -1.0f, 4294967296.0f, 0, UINT32_MAX, WRITE_U32)
SATURATE(I32TruncSatF64S, double, wasmF64Of, int32_t, -2147483649.0, 2147483648.0, INT32_MIN, INT32_MAX, WRITE_U32)
SATURATE(I32TruncSatF64U, double, wasmF64Of, uint32_t, -1.0, 4294967296.0, 0, UINT32_MAX, WRITE_U32)
SATURATE(I64TruncSatF32S, float, wasmF32Of, int64_t, -9223373136366403584.0f, 9223372036854775808.0f, INT64_MIN,
    INT64_MAX, WRITE_U64)
    SATURATE(I64TruncSatF32U, float, wasmF32Of, uint64_t, -1.0f, 18446744073709551616.0f, 0, UINT64_MAX, WRITE_U64)
    SATURATE(I64TruncSatF64S, double, wasmF64Of, int64_t, -9223372036854777856.0, 9223372036854775808.0, INT64_MIN,
        INT64_MAX, WRITE_U64)
    SATURATE(I64TruncSatF64U, double, wasmF64Of, uint64_t, -1.0, 18446744073709551616.0, 0, UINT64_MAX, WRITE_U64)

