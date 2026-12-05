// The interpreter's runtime: the calls into a store, the objects that calls allocate, and the growth of memories and
// tables, which the handlers (wasm_handler.c, wasm_simd.c) and the C++ runtime share.

#include "wasm/src/wasm_exec.h"

#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/vmem.h"

#include "wasm/src/wasm_handler.h"

// The most elements a table may grow to. A growth past it fails, as a growth past the table's maximum does.

// ---------------------------------------------------------------------------------------------------------------------
// Objects

// The bytes of a chunk of objects, and the most bytes of an object, past which an allocation fails.
enum { kHeapChunkSize = 256 * 1024 };
static const uint64_t kMaxObjectSize = (uint64_t)1 << 31;

// A chunk's header: the chunk allocated before it.
typedef struct HeapChunk {
    struct HeapChunk* PR_NULLABLE previous;
    uint64_t padding;               // keeps the objects after the header 16-byte aligned
} HeapChunk;

WasmObject* PR_NULLABLE wasmObjectAllocate(WasmThread* thread, const WasmTypeDef* type, uint64_t size) {
    size = (size + 7) & ~(uint64_t)7;
    if (size > kMaxObjectSize)
        return NULL;
    uint8_t* at = NULL;
    if (thread->allocateFn != NULL) {
        at = (uint8_t*)thread->allocateFn(thread->heapContext, (size_t)size);
        if (at == NULL)
            return NULL;
    } else if (size <= (uint64_t)(thread->heapEnd - thread->heapAt)) {
        at = thread->heapAt;
        thread->heapAt += size;
    } else {
        // An object of more than a quarter of a chunk gets a chunk of its own, and keeps the current one's room.
        bool own = size > kHeapChunkSize / 4;
        size_t bytes = sizeof(HeapChunk) + (own ? (size_t)size : kHeapChunkSize);
        HeapChunk* chunk = (HeapChunk*)prMemoryAllocZeroed(bytes);
        chunk->previous = (HeapChunk*)thread->heapChunks;
        thread->heapChunks = chunk;
        at = (uint8_t*)(chunk + 1);
        if (!own) {
            thread->heapAt = at + size;
            thread->heapEnd = (uint8_t*)chunk + bytes;
        }
    }
    WasmObject* object = (WasmObject*)(void*)at;
    object->type = type;
    return object;
}

WasmArray* PR_NULLABLE wasmArrayAllocate(WasmThread* thread, const WasmTypeDef* type, uint32_t length) {
    uint64_t size = sizeof(WasmArray) + (uint64_t)length * type->fields[0].size;
    WasmArray* array = (WasmArray*)wasmObjectAllocate(thread, type, size);
    if (array != NULL)
        array->length = length;
    return array;
}

void wasmThreadFreeObjects(WasmThread* thread) {
    HeapChunk* chunk = (HeapChunk*)thread->heapChunks;
    while (chunk != NULL) {
        HeapChunk* previous = chunk->previous;
        prMemoryFree(chunk);
        chunk = previous;
    }
    thread->heapChunks = NULL;
    thread->heapAt = NULL;
    thread->heapEnd = NULL;
}

#define WASM_OP_HANDLER(name) wasmOp##name,
const WasmHandler PR_NONNULL wasmHandlers[WasmOpcode_Count] = {WASM_OPS(WASM_OP_HANDLER)};
#undef WASM_OP_HANDLER

const WasmOp wasmExitOp = {.handler = wasmOpExit};
const WasmOp wasmTailReturnOp = {.handler = wasmOpTailReturn};

// ---------------------------------------------------------------------------------------------------------------------
// Calls

// Copies `count` slots, which are few, so that a loop does better than a call of memcpy.
static inline void copySlots(uint64_t* to, const uint64_t* from, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        to[i] = from[i];
}

// What a call from outside the store restores when it ends: the state of the calls that it runs on top of.
typedef struct WasmEntry {
    WasmInstanceData* PR_NULLABLE instance;
    uint64_t* top;
    uint32_t frames;
    bool suspendable;
} WasmEntry;

static WasmEntry enter(WasmThread* thread, bool suspendable) {
    WasmEntry entry = {
        .instance = thread->instance,
        .top = thread->top,
        .frames = thread->frameCount,
        .suspendable = thread->suspendable,
    };
    thread->suspendable = suspendable;
    thread->trap = PrWasmTrap_None;
    return entry;
}

static void suspensionLink(WasmThread* thread, WasmSuspension* suspension) {
    suspension->previous = NULL;
    suspension->next = thread->suspensions;
    if (thread->suspensions != NULL)
        thread->suspensions->previous = suspension;
    thread->suspensions = suspension;
    thread->suspended = suspension;
}

static void suspensionUnlink(WasmThread* thread, WasmSuspension* suspension) {
    if (suspension->previous != NULL)
        suspension->previous->next = suspension->next;
    else
        thread->suspensions = suspension->next;
    if (suspension->next != NULL)
        suspension->next->previous = suspension->previous;
}

// Moves the frames of a call that suspended, from its entry's frame at `entryFp` to the top of the stack, and their
// records from the entry's, the record at `entryFrame`, into a suspension.
PR_NOINLINE static void suspend(WasmThread* thread, uint32_t entryFrame, uint64_t* entryFp, WasmFunction* function) {
    uint32_t frameCount = thread->frameCount - entryFrame;
    uint32_t slotCount = (uint32_t)(thread->top - entryFp);
    // One allocation holds the suspension, its frames' records and their slots, each part at an offset aligned for it,
    // as a record may be less aligned than a slot, where pointers are 32 bits.
    size_t framesAt = (sizeof(WasmSuspension) + _Alignof(WasmFrame) - 1) / _Alignof(WasmFrame) * _Alignof(WasmFrame);
    size_t slotsAt = framesAt + frameCount * sizeof(WasmFrame);
    slotsAt = (slotsAt + _Alignof(uint64_t) - 1) / _Alignof(uint64_t) * _Alignof(uint64_t);
    char* block = (char*)prMemoryAlloc(slotsAt + slotCount * sizeof(uint64_t));
    WasmSuspension* suspension = (WasmSuspension*)(void*)block;
    WasmFrame* frames = (WasmFrame*)(void*)(block + framesAt);
    uint64_t* slots = (uint64_t*)(void*)(block + slotsAt);
    *suspension = (WasmSuspension){
        .function = function, .slots = slots, .values = slots + (thread->suspendValues - entryFp), .frames = frames,
            .slotCount = slotCount, .frameCount = frameCount, .resultSlots = thread->suspendResults,
    };
    copySlots(slots, entryFp, slotCount);
    for (uint32_t i = 0; i < frameCount; ++i) {
        frames[i] = thread->frames[entryFrame + i];
        if (frames[i].fp != NULL)
            frames[i].fp = slots + (frames[i].fp - entryFp);
    }
    suspensionLink(thread, suspension);
}

// Ends a call from outside, whose frame is at `entryFp`: writes its results, or its suspension, and restores the calls
// that it ran on top of. A call that returned has popped its frames and restored the instance already.
static inline PrWasmTrap leave(WasmThread* thread, WasmEntry entry, WasmFunction* function, uint64_t* entryFp,
        uint64_t* PR_NULLABLE values) {
    PrWasmTrap trap = thread->trap;
    thread->trap = PrWasmTrap_None;
    if (trap == PrWasmTrap_None) {
        copySlots(values, entryFp, function->type->resultSlots);
    } else {
        if (trap == PrWasmTrap_Suspended)
            suspend(thread, entry.frames, entryFp, function);
        thread->frameCount = entry.frames;
        thread->instance = entry.instance;
    }
    if (entry.instance != NULL)
        thread->memorySize = entry.instance->memory->size;
    thread->top = entry.top;
    thread->suspendable = entry.suspendable;
    return trap;
}

// Runs the thread from `handler`, which continues at `ip` in the frame at `fp`, until the call from outside ends.
static void run(WasmThread* thread, WasmHandler handler, const WasmOp* ip, uint64_t* fp) {
    WasmMemory* memory = ((WasmInstanceData*)thread->instance)->memory;
    thread->memorySize = memory->size;
#if WASM_TAIL_CALLS
    handler(ip, fp, thread, memory->data);
#else
    thread->fp = fp;
    thread->memory = memory->data;
    ip = handler(ip, fp, thread, memory->data);
    while (ip != NULL)
        ip = ip->handler(ip, thread->fp, thread, thread->memory);
#endif
}

// Calls a host function from outside the store, which suspends with no frames.
static PrWasmTrap callHost(WasmThread* thread, WasmFunction* function, uint64_t* PR_NULLABLE values, bool suspendable) {
    bool outer = thread->suspendable;
    thread->suspendable = suspendable;
    bool called = function->hostFn(function->hostContext, (PrWasmFunction*)function, (PrWasmValue*)values);
    thread->suspendable = outer;
    if (called)
        return PrWasmTrap_None;
    if (thread->suspending) {
        thread->suspending = false;
        WasmSuspension* suspension = (WasmSuspension*)prMemoryAlloc(sizeof(WasmSuspension));
        *suspension = (WasmSuspension){.function = function, .resultSlots = function->type->resultSlots};
        suspensionLink(thread, suspension);
        return PrWasmTrap_Suspended;
    }
    return thread->exception != 0 ? PrWasmTrap_Exception : PrWasmTrap_Host;
}

PrWasmTrap wasmExecute(WasmThread* thread, WasmFunction* function, uint64_t* PR_NULLABLE values, bool suspendable) {
    if (function->code == NULL)
        return callHost(thread, function, values, suspendable);
    uint64_t* fp = thread->top;
    if (thread->frameCount == thread->frameMax || fp + function->frameSlots > thread->stackEnd)
        return PrWasmTrap_Exhaustion;
    copySlots(fp, values, function->type->paramSlots);
    for (uint32_t i = 0; i < function->localSlots; ++i)
        fp[function->paramSlots + i] = 0;

    WasmEntry entry = enter(thread, suspendable);
    thread->frames[thread->frameCount++] = (WasmFrame){.returnIp = &wasmExitOp, .instance = entry.instance};
    thread->instance = function->instance;
    run(thread, function->code->handler, function->code, fp);
    return leave(thread, entry, function, fp, values);
}

PrWasmTrap wasmResume(WasmThread* thread, WasmSuspension* suspension, const uint64_t* PR_NULLABLE results,
        uint64_t exception, uint64_t* PR_NULLABLE values) {
    suspensionUnlink(thread, suspension);
    WasmFunction* function = suspension->function;
    PrWasmTrap trap = PrWasmTrap_None;
    if (suspension->frameCount == 0) {
        if (exception != 0) {
            thread->exception = exception;
            trap = PrWasmTrap_Exception;
        } else {
            copySlots(values, results, suspension->resultSlots);
        }
        prMemoryFree(suspension);
        return trap;
    }
    uint64_t* base = thread->top;
    if (base + suspension->slotCount > thread->stackEnd ||
            thread->frameMax - thread->frameCount < suspension->frameCount) {
        prMemoryFree(suspension);
        return PrWasmTrap_Exhaustion;
    }
    WasmEntry entry = enter(thread, true);
    copySlots(base, suspension->slots, suspension->slotCount);
    for (uint32_t i = 0; i < suspension->frameCount; ++i) {
        WasmFrame frame = suspension->frames[i];
        if (frame.fp != NULL)
            frame.fp = base + (frame.fp - suspension->slots);
        thread->frames[entry.frames + i] = frame;
    }
    // The entry's record returns to whatever call resumes it.
    thread->frames[entry.frames].instance = entry.instance;
    thread->frameCount += suspension->frameCount;
    thread->top = base + suspension->slotCount;

    // The host function's call returns, or throws, to the function that made it.
    WasmFrame* record = &thread->frames[--thread->frameCount];
    thread->instance = record->instance;
    if (exception != 0) {
        thread->exception = exception;
        run(thread, wasmOpResumeThrow, record->returnIp, record->fp);
    } else {
        copySlots(base + (suspension->values - suspension->slots), results, suspension->resultSlots);
        run(thread, wasmOpResume, record->returnIp, record->fp);
    }
    prMemoryFree(suspension);
    return leave(thread, entry, function, base, values);
}

void wasmSuspensionFree(WasmThread* thread, WasmSuspension* suspension) {
    suspensionUnlink(thread, suspension);
    prMemoryFree(suspension);
}

int64_t wasmMemoryGrow(WasmMemory* memory, uint64_t pages) {
    uint64_t old = memory->size / kPrWasmPageSize;
    uint64_t max = memory->limits.hasMax ? memory->limits.max : kPrWasmMaxPages;
    if (pages > max - old)
        return -1;
    if (pages == 0) {
        if (memory->grownFn != NULL)
            memory->grownFn(memory->grownContext, (PrWasmEntity*)(void*)&memory->entity);
        return (int64_t)old;
    }
    uint64_t size = (old + pages) * kPrWasmPageSize;
    if (memory->reserved != 0) {
        if (size > memory->reserved)
            return -1;
        prVmemCommit(memory->data, (size_t)size);
    } else {
        if (size > (uint64_t)(SIZE_MAX / 2))
            return -1;
        memory->data = (uint8_t*)prMemoryRealloc(memory->data, (size_t)size);
        prMemZero(memory->data + memory->size, (size_t)(size - memory->size));
    }
    memory->size = size;
    if (memory->grownFn != NULL)
        memory->grownFn(memory->grownContext, (PrWasmEntity*)(void*)&memory->entity);
    return (int64_t)old;
}

int64_t wasmTableGrow(WasmTable* table, uint32_t count, PrWasmRef initial) {
    uint64_t old = table->size;
    uint64_t max = table->type.limits.hasMax ? table->type.limits.max : kPrWasmMaxTableSize;
    if (max > kPrWasmMaxTableElements)
        max = kPrWasmMaxTableElements;
    if (count > max || old + count > max)
        return -1;
    uint32_t size = (uint32_t)(old + count);
    if (size > table->capacity) {
        uint64_t capacity = (uint64_t)table->capacity * 2;
        if (capacity < size)
            capacity = size;
        if (capacity > max)
            capacity = max;
        table->elements = (PrWasmRef*)prMemoryRealloc(table->elements, (size_t)capacity * sizeof(PrWasmRef));
        table->capacity = (uint32_t)capacity;
    }
    for (uint32_t i = (uint32_t)old; i < size; ++i)
        table->elements[i] = initial;
    table->size = size;
    if (table->grownFn != NULL)
        table->grownFn(table->grownContext, (PrWasmEntity*)(void*)&table->entity);
    return (int64_t)old;
}
