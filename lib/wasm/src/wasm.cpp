// WebAssembly: modules, stores and the objects in them, instantiation, and calls.

#include "pr/wasm.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/vmem.h"

#include "wasm/src/wasm_decode.h"
#include "wasm/src/wasm_exec.h"
#include "wasm/src/wasm_store.h"

namespace pr_impl {

namespace {

// Gives an entity that the store created to the embedder's collector, which frees it (PrWasmEntityCreatedFn), or else
// to the store's list of its kind. The entity can be traced at the call, which may collect.
template <typename Entity>
void adopt(PrWasmStore* store, Entity* entity, PrWasmEntityKind kind, RawArray<Entity*>* list) {
    entity->entity.kind = kind;
    if (store->options.entityCreatedFn != nullptr)
        store->options.entityCreatedFn(store->options.context, static_cast<PrWasmEntity*>(&entity->entity));
    else
        list->push(entity);
}

void reservationsRelease(WasmReservations* reservations) {
    PR_ASSERT(reservations->references > 0);
    if (--reservations->references == 0)
        prMemoryFree(reservations);
}

// Reserves `size` bytes of address space for a memory of the store, within the store's limit, or returns null.
void* PR_NULLABLE reserve(PrWasmStore* store, uint64_t size) {
    const WasmReservations* account = store->reservations;
    if (account->limit != 0 && account->reserved + size > account->limit)
        return nullptr;
    return prVmemTryReserve(size_t(size));
}

// A memory of the store, or null if the process, or the store's limit, has no address space for it.
WasmMemory* PR_NULLABLE memoryCreate(PrWasmStore* store, PrWasmLimits limits) {
    PrWasmMemory* memory = allocZeroed<PrWasmMemory>();
    memory->limits = limits;
    memory->grownFn = store->options.grownFn;
    memory->grownContext = store->options.context;
    uint64_t size = limits.min * kPrWasmPageSize;
#if UINTPTR_MAX > UINT32_MAX
    // A 64-bit process reserves the memory's largest size, so that growth never moves it.
    uint64_t maxPages = limits.hasMax ? limits.max : kPrWasmMaxPages;
    memory->reserved = maxPages * kPrWasmPageSize;
#endif
    if (memory->reserved != 0) {
        memory->data = static_cast<uint8_t*>(reserve(store, memory->reserved));
        // The memories that nothing reaches may hold the address space, which the embedder can free.
        if (memory->data == nullptr && store->options.reclaimFn != nullptr) {
            store->options.reclaimFn(store->options.context);
            memory->data = static_cast<uint8_t*>(reserve(store, memory->reserved));
        }
        if (memory->data == nullptr) {
            prMemoryFree(memory);
            return nullptr;
        }
        memory->reservations = store->reservations;
        memory->reservations->reserved += memory->reserved;
        ++memory->reservations->references;
        if (size != 0)
            prVmemCommit(memory->data, size_t(size));
    } else if (size != 0) {
        memory->data = static_cast<uint8_t*>(prMemoryAllocZeroed(size_t(size)));
    }
    memory->size = size;
    adopt<WasmMemory>(store, memory, PrWasmEntityKind_Memory, &store->memories);
    return memory;
}

void memoryFree(WasmMemory* memory) {
    if (memory->reservations != nullptr) {
        prVmemFree(memory->data, size_t(memory->reserved));
        memory->reservations->reserved -= memory->reserved;
        reservationsRelease(memory->reservations);
    } else if (memory->reserved != 0)
        prVmemFree(memory->data, size_t(memory->reserved));
    else
        prMemoryFree(memory->data);
    prMemoryFree(memory);
}

// A table of the store, or null if its initial size is past the engine's limit.
WasmTable* PR_NULLABLE tableCreate(PrWasmStore* store, PrWasmTableType type, PrWasmRef initial) {
    if (type.limits.min > kPrWasmMaxTableElements)
        return nullptr;
    PrWasmTable* table = allocZeroed<PrWasmTable>();
    table->type = type;
    table->trace = wasmValueTypeTrace(store->engine, type.element);
    // The table's first elements are its from the start, which the embedder learns of as the table's entity is created,
    // so only later growth tells it.
    if (type.limits.min != 0) {
        int64_t grown = wasmTableGrow(table, uint32_t(type.limits.min), initial);
        PR_ASSERT(grown == 0);
        (void)grown;
    }
    adopt<WasmTable>(store, table, PrWasmEntityKind_Table, &store->tables);
    table->grownFn = store->options.grownFn;
    table->grownContext = store->options.context;
    return table;
}

// Writes a field of a constant expression's object from an operand, whose upper half, for a v128, is in `highs`.
void writeOperand(uint8_t* at, uint32_t size, const uint64_t* stack, const uint64_t* highs, uint32_t index) {
    uint64_t slots[2] = {stack[index], highs[index]};
    wasmFieldWriteSlots(at, size, slots);
}

// Evaluates an allocation of a constant expression, whose operands end at `stack + *height`, with a v128's upper half
// in `highs`, on `thread`, and leaves the object in their place. The operands stay on the stack, where a collection
// finds them, until the object holds them. Returns false for an array of more bytes than the engine allows.
bool evaluateAllocation(WasmThread* thread, const WasmTypeDef* type, uint32_t code, uint32_t count, uint64_t* stack,
        const uint64_t* highs, uint32_t* height) {
    thread->evalCount = *height;
    const WasmFieldType* fields = type->fields;
    if (code <= 1) {
        uint8_t* object = reinterpret_cast<uint8_t*>(wasmObjectAllocate(thread, type, type->size));
        uint32_t operands = code == 0 ? type->fieldCount : 0;
        *height -= operands;
        for (uint32_t i = 0; i < operands; ++i)
            writeOperand(object + fields[i].offset, fields[i].size, stack, highs, *height + i);
        stack[(*height)++] = uintptr_t(object);
        return true;
    }
    uint32_t operands = code == 6 ? 2 : code == 7 ? 1 : count;
    uint32_t base = *height - operands;
    uint32_t length = code == 6 ? uint32_t(stack[base + 1]) : code == 7 ? uint32_t(stack[base]) : count;
    WasmArray* array = wasmArrayAllocate(thread, type, length);
    if (array == nullptr)
        return false;
    uint8_t* elements = WASM_ARRAY_ELEMENTS(array);
    uint32_t size = fields[0].size;
    for (uint32_t i = 0; i < length && code != 7; ++i)
        writeOperand(elements + size_t(i) * size, size, stack, highs, code == 8 ? base + i : base);
    *height = base;
    stack[(*height)++] = uintptr_t(array);
    return true;
}

// Evaluates the constant expression `expr` of `module` in `instance`, whose globals and functions it may read, and
// whose objects `thread` allocates, with its operands published for a collection that an allocation runs. Writes a
// v128's upper half to `high`. Evaluates a constant expression into `out`, and a v128's upper half into `high`. Returns
// false if an allocation of it traps, which leaves `out` null.
bool evaluate(const WasmModule* module, const WasmInstanceData* instance, WasmThread* thread, WasmConstExpr expr,
        uint64_t* out, uint64_t* PR_NULLABLE high = nullptr) {
    // The operands, their upper halves and how to trace them, in the frame for the usual short expression.
    constexpr uint32_t kInline = 64;
    uint64_t inlineStack[kInline];
    uint64_t inlineHighs[kInline];
    WasmTrace inlineTraced[kInline];
    bool large = expr.height > kInline;
    uint64_t* stack = large ? static_cast<uint64_t*>(prMemoryAlloc(sizeof(uint64_t) * expr.height)) : inlineStack;
    uint64_t* highs = large ? static_cast<uint64_t*>(prMemoryAllocZeroed(sizeof(uint64_t) * expr.height)) : inlineHighs;
    WasmTrace* traced = large ? static_cast<WasmTrace*>(prMemoryAlloc(sizeof(WasmTrace) * expr.height)) : inlineTraced;
    if (!large)
        prMemZero(inlineHighs, sizeof(inlineHighs));
    auto release = [&] {
        thread->evalValues = nullptr;
        thread->evalTraced = nullptr;
        thread->evalCount = 0;
        if (large) {
            prMemoryFree(stack);
            prMemoryFree(highs);
            prMemoryFree(traced);
        }
    };
    uint32_t height = 0;
    thread->evalValues = stack;
    thread->evalTraced = traced;
    for (uint32_t i = 0; i < expr.count; ++i) {
        const WasmConstOp& op = module->constOps.data[expr.first + i];
        switch (op.opcode) {
            case 0xfb: {
                uint32_t code = uint32_t(op.value);
                if (code == 28)
                    stack[height - 1] = uint32_t(stack[height - 1]) << 1 | 1;
                else if (code <= 8 && !evaluateAllocation(thread, instance->types[op.index], code,
                        uint32_t(op.value >> 32), stack, highs, &height)) {
                    release();
                    *out = 0;
                    return false;
                }
                break;
            }
            case 0xd0:
                stack[height++] = 0;
                break;
            case 0xd2:
                stack[height++] = uintptr_t(instance->functions[op.index]);
                break;
            case 0x23:
                highs[height] = instance->globals[op.index]->high;
                stack[height++] = instance->globals[op.index]->value;
                break;
            case 0x6a:
                --height;
                stack[height - 1] = uint32_t(stack[height - 1] + stack[height]);
                break;
            case 0x6b:
                --height;
                stack[height - 1] = uint32_t(stack[height - 1] - stack[height]);
                break;
            case 0x6c:
                --height;
                stack[height - 1] = uint32_t(stack[height - 1] * stack[height]);
                break;
            case 0x7c:
                --height;
                stack[height - 1] += stack[height];
                break;
            case 0x7d:
                --height;
                stack[height - 1] -= stack[height];
                break;
            case 0x7e:
                --height;
                stack[height - 1] *= stack[height];
                break;
            default:
                highs[height] = op.high;
                stack[height++] = op.value;
                break;
        }
        traced[height - 1] = op.traced;
    }
    if (high != nullptr)
        *high = highs[0];
    *out = stack[0];
    release();
    return true;
}

// Returns true if `actual` limits, a table's or a memory's current ones, satisfy `expected`.
bool limitsMatch(PrWasmLimits actual, PrWasmLimits expected) {
    if (actual.min < expected.min)
        return false;
    if (!expected.hasMax)
        return true;
    return actual.hasMax && actual.max <= expected.max;
}

// Returns true if an import's value matches its type (wasm-core-2/#match-externtype): a function of a subtype, a table
// of the same element type, and a global of the same type if it is mutable, or of a subtype if not.
bool importMatches(const WasmEngine* engine, const PrWasmImport& import, const PrWasmExtern& value) {
    if (value.kind != import.type.kind)
        return false;
    switch (value.kind) {
        case PrWasmExternKind_Function:
            return wasmTypeIsSubtype(&value.function->type->head, &import.type.function->head);
        case PrWasmExternKind_Table: {
            const WasmTable* table = value.table;
            PrWasmLimits actual = table->type.limits;
            actual.min = table->size;
            return table->type.element == import.type.table.element &&
                table->type.address == import.type.table.address && limitsMatch(actual, import.type.table.limits);
        }
        case PrWasmExternKind_Memory: {
            const WasmMemory* memory = value.memory;
            PrWasmLimits actual = memory->limits;
            actual.min = memory->size / kPrWasmPageSize;
            return limitsMatch(actual, import.type.memory);
        }
        case PrWasmExternKind_Global: {
            PrWasmGlobalType actual = value.global->type;
            PrWasmGlobalType expected = import.type.global;
            if (actual.isMutable != expected.isMutable)
                return false;
            if (actual.isMutable)
                return actual.value == expected.value;
            return wasmValueTypeMatches(engine, actual.value, expected.value);
        }
        case PrWasmExternKind_Tag:
            return &value.tag->type->function == import.type.function;
        default:
            return false;
    }
}

// Frees a table, a global, a tag or a function of the host.
void tableFree(WasmTable* table) {
    prMemoryFree(table->elements);
    prMemoryFree(table);
}

void instanceFree(WasmInstanceData* instance) {
    WasmInstance* record = static_cast<WasmInstance*>(instance);
    prMemoryFree(record->elemRefs);
    prMemoryFree(instance->functions);
    prMemoryFree(instance->tables);
    prMemoryFree(instance->globals);
    prMemoryFree(instance->types);
    prMemoryFree(instance->datas);
    prMemoryFree(instance->elems);
    prMemoryFree(instance->tags);
    prMemoryFree(record->defined);
    prWasmModuleRelease(record->module);
    prMemoryFree(record);
}

// Reports a reference of the any, the extern or the exn hierarchy that a collector traces: one that is neither null nor
// an i31.
inline void visitRef(const PrWasmVisitor* visitor, uint64_t ref) {
    if (ref != 0 && !wasmRefIsI31(ref))
        visitor->ref(visitor->context, ref);
}

// Reports an entity, unless it is none (kWasmNoEntity) or the visitor reports no entities.
inline void visitEntity(const PrWasmVisitor* visitor, WasmEntity* entity) {
    if (visitor->entity != nullptr && entity->kind != kWasmNoEntity)
        visitor->entity(visitor->context, static_cast<PrWasmEntity*>(entity));
}

// Reports a function reference, which is its function's entity: its instance's, or its own of the host.
inline void visitFunction(const PrWasmVisitor* visitor, uint64_t ref) {
    if (ref == 0)
        return;
    WasmFunction* function = reinterpret_cast<WasmFunction*>(uintptr_t(ref));
    visitEntity(visitor, function->instance != nullptr ? &function->instance->entity : &function->entity);
}

// Reports a value as `trace` says.
inline void visitTraced(const PrWasmVisitor* visitor, WasmTrace trace, uint64_t value) {
    if (trace == WasmTrace_Ref)
        visitRef(visitor, value);
    else if (trace == WasmTrace_Func)
        visitFunction(visitor, value);
}

// Reports a slot of a frame that a safepoint lists, by the hierarchy that its flag gives (kWasmFuncSlot).
inline void traceSlot(const PrWasmVisitor* visitor, const uint64_t* fp, uint32_t slot) {
    if ((slot & kWasmFuncSlot) != 0)
        visitFunction(visitor, fp[slot & ~kWasmFuncSlot]);
    else
        visitRef(visitor, fp[slot]);
}

// Reports the traced references of the frame at `fp` of a call of `instance`'s code, stopped at `ip`: a call or an
// allocation, which the module's safepoints list, and the instance.
void traceFrame(WasmInstanceData* instance, const WasmOp* ip, const uint64_t* fp, const PrWasmVisitor* visitor) {
    visitEntity(visitor, &instance->entity);
    const WasmModule* module = static_cast<const WasmInstance*>(instance)->module;
    uint32_t op = uint32_t(ip - module->code.data);
    const RawArray<WasmSafepoint>& safepoints = module->safepoints;
    uint32_t low = 0;
    uint32_t high = safepoints.count;
    while (low < high) {
        uint32_t middle = (low + high) / 2;
        if (safepoints.data[middle].op < op)
            low = middle + 1;
        else
            high = middle;
    }
    PR_ASSERT(low < safepoints.count && safepoints.data[low].op == op);
    const WasmSafepoint& safepoint = safepoints.data[low];
    const WasmCodeRecord& code = module->codes.data[safepoint.code];
    const uint32_t* slots = module->safepointSlots.data;
    for (uint32_t i = 0; i < code.localRefCount; ++i)
        traceSlot(visitor, fp, slots[code.localRefs + i]);
    for (uint32_t i = 0; i < safepoint.count; ++i)
        traceSlot(visitor, fp, slots[safepoint.first + i]);
}

// Traces the frames that records name: each record's caller's, at its call. The call of a host function in tail
// position has no caller of its own.
void traceFrames(const WasmFrame* PR_NULLABLE frames, uint32_t count, const PrWasmVisitor* visitor) {
    for (uint32_t i = 0; i < count; ++i) {
        const WasmFrame& frame = frames[i];
        if (frame.fp != nullptr && frame.returnIp != &wasmTailReturnOp)
            traceFrame(frame.instance, frame.returnIp - 1, frame.fp, visitor);
    }
}

// Reports what an entity reaches (prWasmEntityTrace).
void traceEntity(const WasmEntity* entity, const PrWasmVisitor* visitor) {
    switch (entity->kind) {
        case PrWasmEntityKind_Table: {
            const WasmTable* table = reinterpret_cast<const WasmTable*>(entity);
            for (uint32_t i = 0; i < table->size && table->trace != WasmTrace_None; ++i)
                visitTraced(visitor, table->trace, table->elements[i]);
            break;
        }
        case PrWasmEntityKind_Global: {
            const WasmGlobal* global = reinterpret_cast<const WasmGlobal*>(entity);
            visitTraced(visitor, global->trace, global->value);
            break;
        }
        case PrWasmEntityKind_Instance: {
            const WasmInstanceData* data = reinterpret_cast<const WasmInstanceData*>(entity);
            const WasmInstance* instance = static_cast<const WasmInstance*>(data);
            const WasmModule* module = instance->module;
            // The arrays are zeroed until instantiation fills them, which may collect as it evaluates.
            for (uint32_t i = 0; i < module->functions.count && instance->functions != nullptr; ++i) {
                WasmFunction* function = instance->functions[i];
                if (function != nullptr && function->instance != instance)
                    visitFunction(visitor, uintptr_t(function));
            }
            for (uint32_t i = 0; i < module->tables.count && instance->tables != nullptr; ++i) {
                if (instance->tables[i] != nullptr)
                    visitEntity(visitor, &instance->tables[i]->entity);
            }
            for (uint32_t i = 0; i < module->globals.count && instance->globals != nullptr; ++i) {
                if (instance->globals[i] != nullptr)
                    visitEntity(visitor, &instance->globals[i]->entity);
            }
            for (uint32_t i = 0; i < module->tags.count && instance->tags != nullptr; ++i) {
                if (instance->tags[i] != nullptr)
                    visitEntity(visitor, &instance->tags[i]->entity);
            }
            if (instance->memory != nullptr)
                visitEntity(visitor, &instance->memory->entity);
            for (uint32_t e = 0; e < module->elems.count && instance->elems != nullptr; ++e) {
                const WasmElem& elem = instance->elems[e];
                WasmTrace trace = wasmValueTypeTrace(module->engine, module->elems.data[e].type);
                for (uint32_t r = 0; r < elem.count && trace != WasmTrace_None; ++r)
                    visitTraced(visitor, trace, elem.refs[r]);
            }
            break;
        }
        default:
            break;
    }
}

// Frees an entity, as the store frees its own or the embedder's collector asks (prWasmEntityFinalize).
void entityFree(WasmEntity* entity) {
    switch (entity->kind) {
        case PrWasmEntityKind_Function:
        case PrWasmEntityKind_Global:
        case PrWasmEntityKind_Tag:
            prMemoryFree(entity);
            break;
        case PrWasmEntityKind_Memory:
            memoryFree(reinterpret_cast<WasmMemory*>(entity));
            break;
        case PrWasmEntityKind_Table:
            tableFree(reinterpret_cast<WasmTable*>(entity));
            break;
        case PrWasmEntityKind_Instance:
            instanceFree(reinterpret_cast<WasmInstanceData*>(entity));
            break;
        default:
            break;
    }
}

// The suspension that a call ended with, which the thread gives up, if it suspended.
PrWasmSuspension* PR_NULLABLE takeSuspension(WasmThread* thread, PrWasmTrap trap) {
    WasmSuspension* suspension = thread->suspended;
    thread->suspended = nullptr;
    return trap == PrWasmTrap_Suspended ? reinterpret_cast<PrWasmSuspension*>(suspension) : nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// ---------------------------------------------------------------------------------------------------------------------
// Engines

PrWasmEngine* prWasmEngineCreate(void) {
    PrWasmEngine* engine = allocZeroed<PrWasmEngine>();
    wasmEngineInit(engine);
    return engine;
}

void prWasmEngineRetain(PrWasmEngine* engine) {
    engine->references.fetchAddRelaxed(1);
}

void prWasmEngineRelease(PrWasmEngine* PR_NULLABLE engine) {
    if (engine == nullptr || engine->references.fetchSub(1) != 1)
        return;
    wasmEngineReset(engine);
    prMemoryFree(engine);
}

// ---------------------------------------------------------------------------------------------------------------------
// Types

PrWasmHeapType prWasmHeapTypeTop(const PrWasmEngine* engine, PrWasmHeapType heap) {
    return wasmHeapTypeTop(engine, heap);
}

bool prWasmValueTypeMatches(const PrWasmEngine* engine, PrWasmValueType type, PrWasmValueType expected) {
    return wasmValueTypeMatches(engine, type, expected);
}

PrWasmRef prWasmRefFromObject(PrWasmObject* object) {
    return uintptr_t(object);
}

PrWasmObject* PR_NULLABLE prWasmRefObject(PrWasmRef ref) {
    return wasmRefIsObject(ref) ? reinterpret_cast<PrWasmObject*>(uintptr_t(ref)) : nullptr;
}

bool prWasmRefMatches(const PrWasmEngine* engine, PrWasmRef ref, PrWasmValueType type) {
    PR_ASSERT(prWasmValueTypeIsReference(type));
    if (ref == 0)
        return prWasmRefTypeIsNullable(type);
    PrWasmHeapType heap = prWasmRefTypeHeap(type);
    const WasmTypeDef* concrete = heap >= kPrWasmHeapTypeConcrete ? wasmHeapTypeDef(engine, heap) : nullptr;
    return wasmRefMatchesHeap(ref, heap, concrete);
}

uint32_t prWasmFuncTypeParamCount(const PrWasmFuncType* type) {
    return type->paramCount;
}

PrWasmValueType prWasmFuncTypeParam(const PrWasmFuncType* type, uint32_t index) {
    PR_ASSERT(index < type->paramCount);
    return type->types[index];
}

uint32_t prWasmFuncTypeResultCount(const PrWasmFuncType* type) {
    return type->resultCount;
}

PrWasmValueType prWasmFuncTypeResult(const PrWasmFuncType* type, uint32_t index) {
    PR_ASSERT(index < type->resultCount);
    return type->types[type->paramCount + index];
}

uint32_t prWasmFuncTypeWidth(const PrWasmFuncType* type) {
    return type->paramSlots > type->resultSlots ? type->paramSlots : type->resultSlots;
}

// A v128 is the one value of two slots.
bool prWasmFuncTypeMatches(const PrWasmFuncType* type, const PrWasmFuncType* expected) {
    return wasmTypeIsSubtype(&type->head, &expected->head);
}

const PrWasmFuncType* prWasmFuncTypeIntern(PrWasmEngine* engine, const PrWasmValueType* PR_NULLABLE params,
        uint32_t paramCount, const PrWasmValueType* PR_NULLABLE results, uint32_t resultCount) {
    WasmTypeDecl decl = {.kind = WasmTypeKind_Func, .isFinal = true, .paramCount = paramCount};
    if (paramCount != 0)
        decl.values.append(params, paramCount);
    if (resultCount != 0)
        decl.values.append(results, resultCount);
    uint32_t index = 0;
    bool ok = wasmTypesCanonicalize(engine, &decl, 1, &index);
    decl.values.reset();
    return ok ? &wasmTypeDef(engine, index)->function : nullptr;
}

PrWasmHeapType prWasmArrayTypeIntern(PrWasmEngine* engine, PrWasmStorageType element, bool isMutable) {
    WasmTypeDecl decl = {.kind = WasmTypeKind_Array, .isFinal = true};
    WasmFieldType& field = decl.fields.emplace();
    field = {.type = element, .isMutable = isMutable};
    if (element == PrWasmStorageType_I8 || element == PrWasmStorageType_I16) {
        field.type = PrWasmValueType_I32;
        field.packed = element == PrWasmStorageType_I8 ? WasmPacked_I8 : WasmPacked_I16;
    }
    uint32_t index = 0;
    bool ok = wasmTypesCanonicalize(engine, &decl, 1, &index);
    decl.fields.reset();
    return ok ? wasmHeapTypeOf(index) : 0;
}

const PrWasmFuncType* PR_NULLABLE prWasmHeapTypeFuncType(const PrWasmEngine* engine, PrWasmHeapType heap) {
    if (heap < kPrWasmHeapTypeConcrete)
        return nullptr;
    const WasmTypeDef* def = wasmHeapTypeDef(engine, heap);
    return def->kind == WasmTypeKind_Func ? &def->function : nullptr;
}

// ---------------------------------------------------------------------------------------------------------------------
// Modules

PrStatus prWasmModuleCreate(PrWasmEngine* engine, PrByteView bytes, const PrWasmModule* PR_NULLABLE* PR_NONNULL module,
        PrRawString* PR_NULLABLE error) {
    PrWasmModule* created = allocZeroed<PrWasmModule>();
    created->references.storeRelaxed(1);
    prWasmEngineRetain(engine);
    created->engine = engine;
    PrStatus status = wasmModuleDecode(created, bytes, error);
    if (status != PrStatus_Ok) {
        wasmModuleReset(created);
        prWasmEngineRelease(engine);
        prMemoryFree(created);
        *module = nullptr;
        return status;
    }
    *module = created;
    return PrStatus_Ok;
}

void prWasmModuleRetain(const PrWasmModule* module) {
    module->references.fetchAddRelaxed(1);
}

void prWasmModuleRelease(const PrWasmModule* PR_NULLABLE module) {
    if (module == nullptr || module->references.fetchSub(1) != 1)
        return;
    PrWasmModule* owned = const_cast<PrWasmModule*>(module);
    PrWasmEngine* engine = static_cast<PrWasmEngine*>(owned->engine);
    wasmModuleReset(owned);
    prMemoryFree(owned);
    prWasmEngineRelease(engine);
}

PrWasmEngine* prWasmModuleEngine(const PrWasmModule* module) {
    return static_cast<PrWasmEngine*>(module->engine);
}

uint32_t prWasmModuleImportCount(const PrWasmModule* module) {
    return module->imports.count;
}

PrWasmImport prWasmModuleImport(const PrWasmModule* module, uint32_t index) {
    PR_ASSERT(index < module->imports.count);
    return module->imports.data[index];
}

uint32_t prWasmModuleExportCount(const PrWasmModule* module) {
    return module->exports.count;
}

PrWasmExport prWasmModuleExport(const PrWasmModule* module, uint32_t index) {
    PR_ASSERT(index < module->exports.count);
    const WasmExportRecord& record = module->exports.data[index];
    PrWasmExport result = {.name = record.name};
    result.type.kind = record.kind;
    switch (record.kind) {
        case PrWasmExternKind_Function:
            result.type.function = wasmModuleFunctionType(module, record.index);
            break;
        case PrWasmExternKind_Table:
            result.type.table = module->tables.data[record.index].type;
            break;
        case PrWasmExternKind_Memory:
            result.type.memory = module->memories.data[record.index];
            break;
        case PrWasmExternKind_Global:
            result.type.global = module->globals.data[record.index].type;
            break;
        case PrWasmExternKind_Tag:
            result.type.function = &wasmModuleType(module, module->tags.data[record.index])->function;
            break;
        default:
            break;
    }
    return result;
}

uint32_t prWasmModuleCustomSectionCount(const PrWasmModule* module) {
    return module->customSections.count;
}

PrWasmCustomSection prWasmModuleCustomSection(const PrWasmModule* module, uint32_t index) {
    PR_ASSERT(index < module->customSections.count);
    return module->customSections.data[index];
}

// ---------------------------------------------------------------------------------------------------------------------
// Stores

PrWasmStoreOptions prWasmStoreOptionsDefault(void) {
    return {.stackSlots = 1u << 21, .maxFrames = 100000};
}

PrWasmStore* prWasmStoreCreate(PrWasmEngine* engine, const PrWasmStoreOptions* PR_NULLABLE options) {
    PrWasmStoreOptions chosen = options != nullptr ? *options : prWasmStoreOptionsDefault();
    PR_ASSERT(chosen.stackSlots != 0 && chosen.maxFrames != 0);
    PrWasmStore* store = allocZeroed<PrWasmStore>();
    prWasmEngineRetain(engine);
    store->engine = engine;
    store->options = chosen;
    store->reservations = allocZeroed<WasmReservations>();
    store->reservations->references = 1;
    WasmThread& thread = store->thread;
    thread.stack = static_cast<uint64_t*>(prMemoryAlloc(size_t(chosen.stackSlots) * sizeof(uint64_t)));
    thread.stackEnd = thread.stack + chosen.stackSlots;
    thread.top = thread.stack;
    thread.frames = static_cast<WasmFrame*>(prMemoryAlloc(size_t(chosen.maxFrames) * sizeof(WasmFrame)));
    thread.frameMax = chosen.maxFrames;
    PR_ASSERT((chosen.allocateFn == nullptr) == (chosen.writtenFn == nullptr));
    PR_ASSERT((chosen.allocateFn == nullptr) == (chosen.entityCreatedFn == nullptr));
    PR_ASSERT((chosen.entityCreatedFn == nullptr) == (chosen.entityWrittenFn == nullptr));
    thread.allocateFn = chosen.allocateFn;
    thread.writtenFn = chosen.writtenFn;
    thread.entityWrittenFn = chosen.entityWrittenFn;
    thread.interruptFn = chosen.interruptFn;
    thread.pollCountdown = kWasmPollInterval;
    thread.heapContext = chosen.context;
    store->emptyMemory.entity.kind = kWasmNoEntity;
    return store;
}

void prWasmStoreDestroy(PrWasmStore* PR_NULLABLE store) {
    if (store == nullptr)
        return;
    // The store frees its own entities. An embedder's collector frees those that it was given, after the store, maybe.
    for (uint32_t i = 0; i < store->instances.count; ++i)
        entityFree(&store->instances.data[i]->entity);
    for (uint32_t i = 0; i < store->memories.count; ++i)
        entityFree(&store->memories.data[i]->entity);
    for (uint32_t i = 0; i < store->tables.count; ++i)
        entityFree(&store->tables.data[i]->entity);
    for (uint32_t i = 0; i < store->globals.count; ++i)
        entityFree(&store->globals.data[i]->entity);
    for (uint32_t i = 0; i < store->hostFunctions.count; ++i)
        entityFree(&store->hostFunctions.data[i]->entity);
    for (uint32_t i = 0; i < store->tags.count; ++i)
        entityFree(&store->tags.data[i]->entity);
    store->tags.reset();
    store->instances.reset();
    store->memories.reset();
    store->tables.reset();
    store->globals.reset();
    store->hostFunctions.reset();
    while (store->thread.suspensions != nullptr)
        wasmSuspensionFree(&store->thread, store->thread.suspensions);
    wasmThreadFreeObjects(&store->thread);
    prMemoryFree(store->thread.stack);
    prMemoryFree(store->thread.frames);
    reservationsRelease(store->reservations);
    PrWasmEngine* engine = static_cast<PrWasmEngine*>(store->engine);
    prMemoryFree(store);
    prWasmEngineRelease(engine);
}

PrWasmEngine* prWasmStoreEngine(const PrWasmStore* store) {
    return static_cast<PrWasmEngine*>(store->engine);
}

void prWasmStoreSetMaxReserved(PrWasmStore* store, uint64_t bytes) {
    store->reservations->limit = bytes;
}

void prWasmStoreTrace(const PrWasmStore* store, const PrWasmVisitor* visitor) {
    // A store that keeps its entities traces what they reach, which none of them reports.
    for (uint32_t i = 0; i < store->globals.count; ++i)
        traceEntity(&store->globals.data[i]->entity, visitor);
    for (uint32_t i = 0; i < store->tables.count; ++i)
        traceEntity(&store->tables.data[i]->entity, visitor);
    for (uint32_t i = 0; i < store->instances.count; ++i)
        traceEntity(&store->instances.data[i]->entity, visitor);
    const WasmThread& thread = store->thread;
    traceFrames(thread.frames, thread.frameCount, visitor);
    if (thread.safepointFp != nullptr)
        traceFrame(thread.instance, thread.safepointIp, thread.safepointFp, visitor);
    if (thread.instance != nullptr)
        visitEntity(visitor, &thread.instance->entity);
    visitRef(visitor, thread.exception);
    for (uint32_t i = 0; i < thread.evalCount; ++i)
        visitTraced(visitor, thread.evalTraced[i], thread.evalValues[i]);
}

// ---------------------------------------------------------------------------------------------------------------------
// Traps

PrStringView prWasmTrapMessage(PrWasmTrap trap) {
    switch (trap) {
        case PrWasmTrap_None:
            return "";
        case PrWasmTrap_Unreachable:
            return "unreachable";
        case PrWasmTrap_MemoryOutOfBounds:
            return "out of bounds memory access";
        case PrWasmTrap_TableOutOfBounds:
            return "out of bounds table access";
        case PrWasmTrap_NullFunction:
            return "uninitialized element";
        case PrWasmTrap_SignatureMismatch:
            return "indirect call type mismatch";
        case PrWasmTrap_DivideByZero:
            return "integer divide by zero";
        case PrWasmTrap_IntegerOverflow:
            return "integer overflow";
        case PrWasmTrap_InvalidConversion:
            return "invalid conversion to integer";
        case PrWasmTrap_Exhaustion:
            return "call stack exhausted";
        case PrWasmTrap_NullReference:
            return "null reference";
        case PrWasmTrap_ArrayOutOfBounds:
            return "out of bounds array access";
        case PrWasmTrap_CastFailure:
            return "cast failure";
        case PrWasmTrap_AllocationTooLarge:
            return "allocation too large";
        case PrWasmTrap_Exception:
            return "uncaught exception";
        case PrWasmTrap_Host:
            return "host function failed";
        case PrWasmTrap_Suspended:
            return "suspended";
        case PrWasmTrap_Interrupted:
            return "interrupted";
        default:
            return {};
    }
}

PrWasmTag* prWasmTagCreate(PrWasmStore* store, const PrWasmFuncType* type) {
    PR_ASSERT(wasmTypeDef(store->engine, type->head.index) == wasmFuncTypeDef(type));
    PrWasmTag* tag = allocZeroed<PrWasmTag>();
    tag->type = wasmFuncTypeDef(type);
    adopt<WasmTag>(store, tag, PrWasmEntityKind_Tag, &store->tags);
    return tag;
}

const PrWasmFuncType* prWasmTagType(const PrWasmTag* tag) {
    return &tag->type->function;
}

PrWasmObject* PR_NULLABLE prWasmObjectCreateException(PrWasmStore* store, PrWasmTag* tag, const PrWasmValue* PR_NULLABLE values) {
    const WasmTypeDef* type = tag->type;
    WasmException* exception = reinterpret_cast<WasmException*>(wasmObjectAllocate(&store->thread, type, type->size));
    if (exception == nullptr)
        return nullptr;
    exception->tag = tag;
    uint8_t* bytes = reinterpret_cast<uint8_t*>(exception);
    const uint64_t* at = reinterpret_cast<const uint64_t*>(values);
    for (uint32_t i = 0; i < type->fieldCount; ++i) {
        at += wasmFieldWriteSlots(bytes + type->fields[i].offset, type->fields[i].size, at);
    }
    return reinterpret_cast<PrWasmObject*>(exception);
}

bool prWasmObjectIsException(const PrWasmObject* object) {
    return object->type->kind == WasmTypeKind_Func;
}

PrWasmTag* prWasmObjectExceptionTag(const PrWasmObject* exception) {
    PR_ASSERT(prWasmObjectIsException(exception));
    return static_cast<PrWasmTag*>(const_cast<WasmTag*>(reinterpret_cast<const WasmException*>(exception)->tag));
}

PrWasmValue prWasmObjectExceptionArg(const PrWasmObject* exception, uint32_t index) {
    PR_ASSERT(prWasmObjectIsException(exception) && index < exception->type->fieldCount);
    const WasmFieldType& field = exception->type->fields[index];
    PR_ASSERT(field.size != 16);
    return {.bits = wasmFieldRead(reinterpret_cast<const uint8_t*>(exception) + field.offset, field.size)};
}

void prWasmStoreThrow(PrWasmStore* store, PrWasmObject* exception) {
    store->thread.exception = uintptr_t(exception);
}

PrWasmObject* PR_NULLABLE prWasmStoreTakeException(PrWasmStore* store) {
    PrWasmObject* exception = reinterpret_cast<PrWasmObject*>(uintptr_t(store->thread.exception));
    store->thread.exception = 0;
    return exception;
}

// ---------------------------------------------------------------------------------------------------------------------
// Functions

PrWasmFunction* prWasmFunctionCreateHost(PrWasmStore* store, const PrWasmFuncType* type, uint32_t index, PrWasmHostFn fn,
        void* PR_NULLABLE context) {
    PR_ASSERT(wasmTypeDef(store->engine, type->head.index) == wasmFuncTypeDef(type));
    PrWasmFunction* function = allocZeroed<PrWasmFunction>();
    function->type = type;
    function->index = index;
    function->hostFn = fn;
    function->hostContext = context;
    adopt<WasmFunction>(store, function, PrWasmEntityKind_Function, &store->hostFunctions);
    return function;
}

const PrWasmFuncType* prWasmFunctionType(const PrWasmFunction* function) {
    return function->type;
}

uint32_t prWasmFunctionIndex(const PrWasmFunction* function) {
    return function->index;
}

void* PR_NULLABLE prWasmFunctionHostContext(const PrWasmFunction* function) {
    return function->code == nullptr ? function->hostContext : nullptr;
}

void* PR_NULLABLE prWasmFunctionSlot(const PrWasmFunction* function) {
    return function->slot;
}

void prWasmFunctionSetSlot(PrWasmFunction* function, void* PR_NULLABLE slot) {
    function->slot = slot;
}

PrWasmTrap prWasmFunctionCall(PrWasmStore* store, PrWasmFunction* function, PrWasmValue* PR_NULLABLE values) {
    return wasmExecute(&store->thread, function, reinterpret_cast<uint64_t*>(values), false);
}

// ---------------------------------------------------------------------------------------------------------------------
// Suspension

PrWasmTrap prWasmFunctionCallSuspendable(PrWasmStore* store, PrWasmFunction* function, PrWasmValue* PR_NULLABLE values,
        PrWasmSuspension* PR_NULLABLE* PR_NONNULL suspension) {
    PrWasmTrap trap = wasmExecute(&store->thread, function, reinterpret_cast<uint64_t*>(values), true);
    *suspension = takeSuspension(&store->thread, trap);
    return trap;
}

bool prWasmStoreCanSuspend(const PrWasmStore* store) {
    return store->thread.suspendable;
}

void prWasmStoreSuspend(PrWasmStore* store) {
    PR_ASSERT(store->thread.suspendable);
    store->thread.suspending = true;
}

PrWasmTrap prWasmSuspensionResume(PrWasmStore* store, PrWasmSuspension* suspension,
        const PrWasmValue* PR_NULLABLE results, PrWasmObject* PR_NULLABLE exception, PrWasmValue* PR_NULLABLE values,
        PrWasmSuspension* PR_NULLABLE* PR_NONNULL next) {
    PrWasmTrap trap = wasmResume(&store->thread, reinterpret_cast<WasmSuspension*>(suspension),
        reinterpret_cast<const uint64_t*>(results), prWasmRefFromObject(exception),
        reinterpret_cast<uint64_t*>(values));
    *next = takeSuspension(&store->thread, trap);
    return trap;
}

void prWasmSuspensionAbandon(PrWasmStore* store, PrWasmSuspension* suspension) {
    wasmSuspensionFree(&store->thread, reinterpret_cast<WasmSuspension*>(suspension));
}

void prWasmSuspensionTrace(const PrWasmSuspension* suspension, const PrWasmVisitor* visitor) {
    const WasmSuspension* suspended = reinterpret_cast<const WasmSuspension*>(suspension);
    visitFunction(visitor, uintptr_t(suspended->function));
    traceFrames(suspended->frames, suspended->frameCount, visitor);
}

// ---------------------------------------------------------------------------------------------------------------------
// Objects

PrWasmHeapType prWasmObjectType(const PrWasmObject* object) {
    return wasmHeapTypeOf(wasmTypeIndex(object->type));
}

uint32_t prWasmArrayLength(const PrWasmObject* array) {
    PR_ASSERT(array->type->kind == WasmTypeKind_Array);
    return reinterpret_cast<const WasmArray*>(array)->length;
}

void* prWasmArrayElements(PrWasmObject* array) {
    PR_ASSERT(array->type->kind == WasmTypeKind_Array);
    return WASM_ARRAY_ELEMENTS(reinterpret_cast<WasmArray*>(array));
}

void prWasmObjectTrace(const PrWasmObject* object, const PrWasmVisitor* visitor) {
    const WasmTypeDef* type = object->type;
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(object);
    // An exception's arguments are the fields of its tag's function type, and it reaches its tag.
    if (type->kind != WasmTypeKind_Array) {
        if (type->kind == WasmTypeKind_Func)
            visitEntity(visitor, const_cast<WasmEntity*>(&reinterpret_cast<const WasmException*>(object)->tag->entity));
        for (uint32_t i = 0; i < type->fieldCount; ++i) {
            if (type->fields[i].traced != WasmTrace_None)
                visitTraced(visitor, type->fields[i].traced, wasmFieldRead(bytes + type->fields[i].offset, 8));
        }
        return;
    }
    WasmTrace trace = type->fields[0].traced;
    if (trace == WasmTrace_None)
        return;
    const WasmArray* array = reinterpret_cast<const WasmArray*>(object);
    const uint8_t* elements = bytes + sizeof(WasmArray);
    for (uint32_t i = 0; i < array->length; ++i)
        visitTraced(visitor, trace, wasmFieldRead(elements + size_t(i) * 8, 8));
}

void* PR_NULLABLE prWasmObjectSlot(const PrWasmObject* object) {
    return object->slot;
}

void prWasmObjectSetSlot(PrWasmObject* object, void* PR_NULLABLE slot) {
    object->slot = slot;
}

// ---------------------------------------------------------------------------------------------------------------------
// Memories

PrWasmMemory* prWasmMemoryCreate(PrWasmStore* store, PrWasmLimits limits) {
    PR_ASSERT(limits.min <= kPrWasmMaxPages && (!limits.hasMax || (limits.max <= kPrWasmMaxPages &&
        limits.min <= limits.max)));
    return static_cast<PrWasmMemory*>(memoryCreate(store, limits));
}

PrWasmLimits prWasmMemoryType(const PrWasmMemory* memory) {
    PrWasmLimits limits = memory->limits;
    limits.min = memory->size / kPrWasmPageSize;
    return limits;
}

uint8_t* PR_NULLABLE prWasmMemoryData(const PrWasmMemory* memory) {
    return memory->data;
}

uint64_t prWasmMemorySize(const PrWasmMemory* memory) {
    return memory->size;
}

bool prWasmMemoryGrow(PrWasmMemory* memory, uint64_t pages, uint64_t* PR_NULLABLE oldPages) {
    int64_t old = wasmMemoryGrow(memory, pages);
    if (old < 0)
        return false;
    if (oldPages != nullptr)
        *oldPages = uint64_t(old);
    return true;
}

void* PR_NULLABLE prWasmMemorySlot(const PrWasmMemory* memory) {
    return memory->slot;
}

void prWasmMemorySetSlot(PrWasmMemory* memory, void* PR_NULLABLE slot) {
    memory->slot = slot;
}

// ---------------------------------------------------------------------------------------------------------------------
// Tables

PrWasmTable* prWasmTableCreate(PrWasmStore* store, PrWasmTableType type, PrWasmValue initial) {
    PR_ASSERT(prWasmValueTypeIsReference(type.element) && type.limits.min <= kPrWasmMaxTableSize &&
        (!type.limits.hasMax || (type.limits.max <= kPrWasmMaxTableSize && type.limits.min <= type.limits.max)));
    return static_cast<PrWasmTable*>(tableCreate(store, type, initial.bits));
}

PrWasmTableType prWasmTableType(const PrWasmTable* table) {
    PrWasmTableType type = table->type;
    type.limits.min = table->size;
    return type;
}

uint32_t prWasmTableSize(const PrWasmTable* table) {
    return table->size;
}

PrWasmValue prWasmTableElement(const PrWasmTable* table, uint32_t index) {
    PR_ASSERT(index < table->size);
    PrWasmValue value = {};
    value.bits = table->elements[index];
    return value;
}

void prWasmTableSetElement(PrWasmStore* store, PrWasmTable* table, uint32_t index, PrWasmValue value) {
    PR_ASSERT(index < table->size);
    table->elements[index] = value.bits;
    wasmEntityWritten(&store->thread, &table->entity);
}

bool prWasmTableGrow(PrWasmStore* store, PrWasmTable* table, uint32_t count, PrWasmValue initial, uint32_t* PR_NULLABLE oldSize) {
    int64_t old = wasmTableGrow(table, count, initial.bits);
    if (old < 0)
        return false;
    wasmEntityWritten(&store->thread, &table->entity);
    if (oldSize != nullptr)
        *oldSize = uint32_t(old);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Globals

PrWasmGlobal* prWasmGlobalCreate(PrWasmStore* store, PrWasmGlobalType type, const PrWasmValue* value) {
    PrWasmGlobal* global = allocZeroed<PrWasmGlobal>();
    global->type = type;
    global->trace = wasmValueTypeTrace(store->engine, type.value);
    global->value = value[0].bits;
    if (type.value == PrWasmValueType_V128)
        global->high = value[1].bits;
    adopt<WasmGlobal>(store, global, PrWasmEntityKind_Global, &store->globals);
    return global;
}

PrWasmGlobalType prWasmGlobalType(const PrWasmGlobal* global) {
    return global->type;
}

void prWasmGlobalValue(const PrWasmGlobal* global, PrWasmValue* out) {
    out[0].bits = global->value;
    if (global->type.value == PrWasmValueType_V128)
        out[1].bits = global->high;
}

void prWasmGlobalSetValue(PrWasmStore* store, PrWasmGlobal* global, const PrWasmValue* value) {
    global->value = value[0].bits;
    if (global->type.value == PrWasmValueType_V128)
        global->high = value[1].bits;
    wasmEntityWritten(&store->thread, &global->entity);
}

// ---------------------------------------------------------------------------------------------------------------------
// Instances

PrStatus prWasmInstanceCreate(PrWasmStore* store, const PrWasmModule* module, const PrWasmExtern* PR_NULLABLE imports,
        uint32_t importCount, PrWasmInstance* PR_NULLABLE* PR_NONNULL instance, PrWasmInstantiateError* PR_NULLABLE error) {
    PR_ASSERT(importCount == module->imports.count && module->engine == store->engine);
    *instance = nullptr;
    if (error != nullptr)
        *error = {.import = kWasmNone};
    for (uint32_t i = 0; i < importCount; ++i) {
        if (!importMatches(module->engine, module->imports.data[i], imports[i])) {
            if (error != nullptr)
                error->import = i;
            return PrStatus_NotAllowed;
        }
    }

    PrWasmInstance* created = allocZeroed<PrWasmInstance>();
    prWasmModuleRetain(module);
    created->module = module;
    created->memory = &store->emptyMemory;

    created->types = static_cast<const WasmTypeDef**>(
        prMemoryAlloc(size_t(module->types.count + 1) * sizeof(const WasmTypeDef*)));
    for (uint32_t i = 0; i < module->types.count; ++i)
        created->types[i] = wasmModuleType(module, i);

    // The instance's arrays are zeroed, so that a collection that instantiation runs traces what is in them so far.
    created->functions = static_cast<WasmFunction**>(
        prMemoryAllocZeroed(size_t(module->functions.count + 1) * sizeof(WasmFunction*)));
    created->tables = static_cast<WasmTable**>(
        prMemoryAllocZeroed(size_t(module->tables.count + 1) * sizeof(WasmTable*)));
    created->globals = static_cast<WasmGlobal**>(
        prMemoryAllocZeroed(size_t(module->globals.count + 1) * sizeof(WasmGlobal*)));
    created->tags = static_cast<WasmTag**>(prMemoryAllocZeroed(size_t(module->tags.count + 1) * sizeof(WasmTag*)));
    adopt<WasmInstanceData>(store, created, PrWasmEntityKind_Instance, &store->instances);
    // Each reference that the instance takes from here on is written with the barrier, before anything that can
    // collect, as a collection can make the instance old at any adopt or evaluation.
    auto written = [&] { wasmEntityWritten(&store->thread, &created->entity); };
    created->code = module->code.data;
    created->ranges = module->catchRanges.data;
    created->rangeCount = module->catchRanges.count;
    created->clauses = module->catchClauses.data;
    WasmMemory* memories[1] = {};
    for (uint32_t i = 0, function = 0, table = 0, memory = 0, global = 0, tag = 0; i < importCount; ++i) {
        switch (imports[i].kind) {
            case PrWasmExternKind_Function:
                created->functions[function++] = imports[i].function;
                break;
            case PrWasmExternKind_Table:
                created->tables[table++] = imports[i].table;
                break;
            case PrWasmExternKind_Memory:
                memories[memory++] = imports[i].memory;
                break;
            case PrWasmExternKind_Global:
                created->globals[global++] = imports[i].global;
                break;
            case PrWasmExternKind_Tag:
                created->tags[tag++] = imports[i].tag;
                break;
            default:
                break;
        }
    }
    written();
    for (uint32_t i = module->importedTags; i < module->tags.count; ++i) {
        created->tags[i] = prWasmTagCreate(store, &wasmModuleType(module, module->tags.data[i])->function);
        written();
    }

    uint32_t definedCount = module->functions.count - module->importedFunctions;
    created->defined = static_cast<WasmFunction*>(prMemoryAllocZeroed(size_t(definedCount + 1) * sizeof(WasmFunction)));
    for (uint32_t i = 0; i < definedCount; ++i) {
        const WasmCodeRecord& code = module->codes.data[i];
        WasmFunction* function = &created->defined[i];
        function->type = &created->types[module->functions.data[module->importedFunctions + i]]->function;
        function->instance = created;
        function->code = module->code.data + code.start;
        function->paramSlots = code.paramSlots;
        function->localSlots = code.localSlots;
        function->frameSlots = code.frameSlots;
        function->index = module->importedFunctions + i;
        created->functions[module->importedFunctions + i] = function;
    }

    // A constant expression's allocation that traps, or a memory that the process has no room for, ends the
    // instantiation, with what it made so far left to the store.
    PrWasmTrap trap = PrWasmTrap_None;
    auto evaluated = [&](WasmConstExpr expr, uint64_t* out, uint64_t* high = nullptr) {
        if (evaluate(module, created, &store->thread, expr, out, high))
            return true;
        trap = PrWasmTrap_AllocationTooLarge;
        return false;
    };
    for (uint32_t i = module->importedTables; i < module->tables.count && trap == PrWasmTrap_None; ++i) {
        const WasmTableRecord& record = module->tables.data[i];
        uint64_t initial = 0;
        if (record.init.count != 0 && !evaluated(record.init, &initial))
            break;
        created->tables[i] = tableCreate(store, record.type, initial);
        if (created->tables[i] == nullptr)
            return PrStatus_Limit;
        written();
    }
    if (trap != PrWasmTrap_None) {
        if (error != nullptr)
            error->trap = trap;
        return PrStatus_InvalidState;
    }
    if (module->memories.count != 0) {
        if (module->importedMemories == 0) {
            memories[0] = memoryCreate(store, module->memories.data[0]);
            if (memories[0] == nullptr)
                return PrStatus_Limit;
        }
        created->memory = memories[0];
        written();
    }
    for (uint32_t i = module->importedGlobals; i < module->globals.count && trap == PrWasmTrap_None; ++i) {
        const WasmGlobalRecord& record = module->globals.data[i];
        // The global's value is evaluated before it is created, as the evaluation may collect.
        uint64_t high = 0;
        uint64_t value = 0;
        if (!evaluated(record.init, &value, &high))
            break;
        PrWasmGlobal* global = allocZeroed<PrWasmGlobal>();
        global->type = record.type;
        global->trace = wasmValueTypeTrace(store->engine, record.type.value);
        global->value = value;
        global->high = high;
        created->globals[i] = global;
        adopt<WasmGlobal>(store, global, PrWasmEntityKind_Global, &store->globals);
        written();
    }

    created->elems = static_cast<WasmElem*>(prMemoryAllocZeroed(size_t(module->elems.count + 1) * sizeof(WasmElem)));
    PrWasmRef* refs = static_cast<PrWasmRef*>(
        prMemoryAllocZeroed(size_t(module->elemItems.count + 1) * sizeof(PrWasmRef)));
    created->elemRefs = refs;
    for (uint32_t i = 0; i < module->elems.count; ++i) {
        const WasmElemRecord& record = module->elems.data[i];
        WasmElem& elem = created->elems[i];
        elem.refs = refs + record.first;
        elem.count = record.mode == WasmSegmentMode_Declarative ? 0 : record.count;
        for (uint32_t item = 0; item < record.count && trap == PrWasmTrap_None; ++item) {
            uint64_t ref = 0;
            if (evaluated(module->elemItems.data[record.first + item], &ref))
                refs[record.first + item] = ref;
            written();
        }
    }
    created->datas = static_cast<WasmData*>(prMemoryAllocZeroed(size_t(module->datas.count + 1) * sizeof(WasmData)));
    for (uint32_t i = 0; i < module->datas.count; ++i) {
        const WasmDataRecord& record = module->datas.data[i];
        created->datas[i] = {.bytes = module->bytes + record.start, .size = record.size};
    }

    for (uint32_t i = 0; i < module->elems.count && trap == PrWasmTrap_None; ++i) {
        const WasmElemRecord& record = module->elems.data[i];
        if (record.mode != WasmSegmentMode_Active)
            continue;
        WasmTable* table = created->tables[record.table];
        uint64_t offset = 0;
        evaluate(module, created, &store->thread, record.offset, &offset);
        offset = uint32_t(offset);
        if (offset + record.count > table->size) {
            trap = PrWasmTrap_TableOutOfBounds;
            break;
        }
        if (record.count != 0)
            prMemCopy(table->elements + offset, refs + record.first, record.count * sizeof(PrWasmRef));
        wasmEntityWritten(&store->thread, &table->entity);
        created->elems[i].count = 0;
    }
    for (uint32_t i = 0; i < module->datas.count && trap == PrWasmTrap_None; ++i) {
        const WasmDataRecord& record = module->datas.data[i];
        if (record.mode != WasmSegmentMode_Active)
            continue;
        WasmMemory* memory = created->memory;
        uint64_t offset = 0;
        evaluate(module, created, &store->thread, record.offset, &offset);
        offset = uint32_t(offset);
        if (offset + record.size > memory->size) {
            trap = PrWasmTrap_MemoryOutOfBounds;
            break;
        }
        if (record.size != 0)
            prMemCopy(memory->data + offset, module->bytes + record.start, record.size);
        created->datas[i] = {};
    }
    if (trap == PrWasmTrap_None && module->start != kWasmNone)
        trap = wasmExecute(&store->thread, created->functions[module->start], nullptr, false);
    if (trap != PrWasmTrap_None) {
        if (error != nullptr)
            error->trap = trap;
        return PrStatus_InvalidState;
    }
    *instance = created;
    return PrStatus_Ok;
}

const PrWasmModule* prWasmInstanceModule(const PrWasmInstance* instance) {
    return instance->module;
}

PrWasmExtern prWasmInstanceExport(const PrWasmInstance* instance, uint32_t index) {
    const WasmModule* module = instance->module;
    PR_ASSERT(index < module->exports.count);
    const WasmExportRecord& record = module->exports.data[index];
    PrWasmExtern value = {.kind = record.kind};
    switch (record.kind) {
        case PrWasmExternKind_Function:
            value.function = static_cast<PrWasmFunction*>(instance->functions[record.index]);
            break;
        case PrWasmExternKind_Table:
            value.table = static_cast<PrWasmTable*>(instance->tables[record.index]);
            break;
        case PrWasmExternKind_Memory:
            value.memory = static_cast<PrWasmMemory*>(instance->memory);
            break;
        case PrWasmExternKind_Global:
            value.global = static_cast<PrWasmGlobal*>(instance->globals[record.index]);
            break;
        case PrWasmExternKind_Tag:
            value.tag = static_cast<PrWasmTag*>(instance->tags[record.index]);
            break;
        default:
            break;
    }
    return value;
}

// ---------------------------------------------------------------------------------------------------------------------
// Entities

PrWasmEntityKind prWasmEntityKind(const PrWasmEntity* entity) {
    return entity->kind;
}

void* PR_NULLABLE prWasmEntitySlot(const PrWasmEntity* entity) {
    return entity->slot;
}

void prWasmEntitySetSlot(PrWasmEntity* entity, void* PR_NULLABLE slot) {
    entity->slot = slot;
}

PrWasmEntity* prWasmFunctionEntity(PrWasmFunction* function) {
    WasmEntity* entity = function->instance != nullptr ? &function->instance->entity : &function->entity;
    return static_cast<PrWasmEntity*>(entity);
}

PrWasmEntity* PR_NULLABLE prWasmMemoryEntity(PrWasmMemory* memory) {
    return memory->entity.kind != kWasmNoEntity ? static_cast<PrWasmEntity*>(&memory->entity) : nullptr;
}

PrWasmEntity* prWasmTableEntity(PrWasmTable* table) {
    return static_cast<PrWasmEntity*>(&table->entity);
}

PrWasmEntity* prWasmGlobalEntity(PrWasmGlobal* global) {
    return static_cast<PrWasmEntity*>(&global->entity);
}

PrWasmEntity* prWasmTagEntity(PrWasmTag* tag) {
    return static_cast<PrWasmEntity*>(&tag->entity);
}

PrWasmEntity* prWasmInstanceEntity(PrWasmInstance* instance) {
    return static_cast<PrWasmEntity*>(&instance->entity);
}

PrWasmFunction* PR_NULLABLE prWasmEntityFunction(PrWasmEntity* entity) {
    return entity->kind == PrWasmEntityKind_Function ? reinterpret_cast<PrWasmFunction*>(entity) : nullptr;
}

PrWasmMemory* PR_NULLABLE prWasmEntityMemory(PrWasmEntity* entity) {
    return entity->kind == PrWasmEntityKind_Memory ? reinterpret_cast<PrWasmMemory*>(entity) : nullptr;
}

PrWasmTable* PR_NULLABLE prWasmEntityTable(PrWasmEntity* entity) {
    return entity->kind == PrWasmEntityKind_Table ? reinterpret_cast<PrWasmTable*>(entity) : nullptr;
}

uint64_t prWasmEntityBytes(const PrWasmEntity* entity) {
    if (entity->kind == PrWasmEntityKind_Memory)
        return reinterpret_cast<const WasmMemory*>(entity)->size;
    if (entity->kind == PrWasmEntityKind_Table)
        return uint64_t(reinterpret_cast<const WasmTable*>(entity)->capacity) * sizeof(PrWasmRef);
    return 0;
}

PrWasmInstance* PR_NULLABLE prWasmEntityInstance(PrWasmEntity* entity) {
    return entity->kind == PrWasmEntityKind_Instance ? reinterpret_cast<PrWasmInstance*>(entity) : nullptr;
}

void prWasmEntityTrace(const PrWasmEntity* entity, const PrWasmVisitor* visitor) {
    traceEntity(entity, visitor);
}

void prWasmEntityFinalize(PrWasmEntity* entity) {
    entityFree(entity);
}
