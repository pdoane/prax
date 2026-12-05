// Types: the canonical types that every module's types are, which the process shares, and how they match.

#include "wasm/src/wasm_types.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"

namespace pr_impl {

namespace {

constexpr uint32_t kChunkSize = 1u << kWasmTypeChunkBits;
constexpr uint32_t kNoGroup = 0xffffffffu;

void appendKey(RawArray<uint32_t>* key, const WasmTypeDecl& decl) {
    key->push(decl.kind);
    key->push(decl.isFinal ? 1 : 0);
    key->push(decl.supertype);
    key->push(decl.paramCount);
    key->push(decl.values.count);
    key->append(decl.values.data, decl.values.count);
    key->push(decl.fields.count);
    for (uint32_t i = 0; i < decl.fields.count; ++i) {
        const WasmFieldType& field = decl.fields.data[i];
        key->push(field.type);
        key->push(uint32_t(field.packed) | (field.isMutable ? 0x100u : 0));
    }
}

// The canonical form of a value type of a group whose first canonical index is `first`.
PrWasmValueType resolve(PrWasmValueType type, uint32_t first) {
    if (!prWasmValueTypeIsReference(type))
        return type;
    PrWasmHeapType heap = prWasmRefTypeHeap(type);
    if (heap < kWasmRecHeapType)
        return type;
    return prWasmRefType(wasmHeapTypeOf(first + (heap - kWasmRecHeapType)), prWasmRefTypeIsNullable(type));
}

// The canonical index of a supertype of a group whose first canonical index is `first`.
uint32_t resolveIndex(PrWasmHeapType heap, uint32_t first) {
    if (heap >= kWasmRecHeapType)
        return first + (heap - kWasmRecHeapType);
    return heap - kPrWasmHeapTypeConcrete;
}

WasmTypeDef* slot(WasmEngine& r, uint32_t index) {
    uint32_t chunk = index >> kWasmTypeChunkBits;
    if (r.chunks[chunk] == nullptr)
        r.chunks[chunk] = allocZeroedArray<WasmTypeDef>(kChunkSize);
    return &r.chunks[chunk][index & (kChunkSize - 1)];
}

void insertBucket(WasmEngine& r, uint32_t group) {
    uint32_t mask = r.buckets.count - 1;
    uint32_t at = uint32_t(r.groups.data[group].hash) & mask;
    while (r.buckets.data[at] != kNoGroup)
        at = (at + 1) & mask;
    r.buckets.data[at] = group;
}

// The bytes of a field's storage type.
uint8_t fieldSize(const WasmFieldType& field) {
    switch (field.packed) {
        case WasmPacked_I8:
            return 1;
        case WasmPacked_I16:
            return 2;
        default:
            if (field.type == PrWasmValueType_V128)
                return 16;
            return field.type == PrWasmValueType_I32 || field.type == PrWasmValueType_F32 ? 4 : 8;
    }
}

// The alignment of a field in an object, which a v128's is read and written without.
uint32_t fieldAlignment(const WasmFieldType& field) {
    return field.size < 8 ? field.size : 8;
}

// The slots of the values of a function type's parameters or results.
uint32_t slotsOf(const PrWasmValueType* types, uint32_t count) {
    uint32_t slots = 0;
    for (uint32_t i = 0; i < count; ++i)
        slots += types[i] == PrWasmValueType_V128 ? 2 : 1;
    return slots;
}

// Fills the canonical type at `index` from its declaration.
void define(WasmEngine& r, uint32_t index, const WasmTypeDecl& decl, uint32_t first) {
    WasmTypeDef* def = slot(r, index);
    def->kind = decl.kind;
    def->isFinal = decl.isFinal;
    WasmTypeHead& head = def->function.head;
    head.index = index;
    if (decl.kind == WasmTypeKind_Func) {
        PrWasmValueType* values = allocZeroedArray<PrWasmValueType>(decl.values.count + 1);
        for (uint32_t i = 0; i < decl.values.count; ++i)
            values[i] = resolve(decl.values.data[i], first);
        def->function.paramCount = decl.paramCount;
        def->function.resultCount = decl.values.count - decl.paramCount;
        def->function.paramSlots = slotsOf(values, def->function.paramCount);
        def->function.resultSlots = slotsOf(values + def->function.paramCount, def->function.resultCount);
        def->function.types = values;
        // The parameters are the fields of an exception of a tag of the type, after its header (WasmException).
        WasmFieldType* fields = allocZeroedArray<WasmFieldType>(decl.paramCount + 1);
        uint32_t size = sizeof(WasmException);
        for (uint32_t i = 0; i < decl.paramCount; ++i) {
            fields[i].type = values[i];
            fields[i].size = fieldSize(fields[i]);
            size = alignUp(size, fieldAlignment(fields[i]));
            fields[i].offset = size;
            size += fields[i].size;
        }
        def->fieldCount = decl.paramCount;
        def->fields = fields;
        def->size = alignUp(size, 8u);
    }
    if (decl.kind == WasmTypeKind_Struct)
        def->size = sizeof(WasmObject);
    if (decl.fields.count != 0) {
        WasmFieldType* fields = allocZeroedArray<WasmFieldType>(decl.fields.count);
        uint32_t size = sizeof(WasmObject);
        for (uint32_t i = 0; i < decl.fields.count; ++i) {
            fields[i] = decl.fields.data[i];
            fields[i].type = resolve(fields[i].type, first);
            fields[i].size = fieldSize(fields[i]);
            // A struct's fields keep their order, each at its natural alignment, so that a subtype's fields, which
            // begin with its supertype's, are where the supertype's are.
            if (decl.kind == WasmTypeKind_Struct) {
                size = alignUp(size, fieldAlignment(fields[i]));
                fields[i].offset = size;
                size += fields[i].size;
            }
        }
        def->fieldCount = decl.fields.count;
        def->fields = fields;
        def->size = alignUp(size, 8u);
    }
    // A supertype in the group precedes the type, so it is defined already.
    const WasmTypeDef* super = decl.supertype != 0 ? wasmTypeDef(&r, resolveIndex(decl.supertype, first)) : nullptr;
    const WasmTypeHead* superHead = super != nullptr ? wasmTypeHead(super) : nullptr;
    head.depth = superHead != nullptr ? superHead->depth + 1 : 0;
    uint32_t* ancestors = allocZeroedArray<uint32_t>(head.depth + 1);
    if (superHead != nullptr)
        prMemCopy(ancestors, superHead->ancestors, size_t(superHead->depth + 1) * sizeof(uint32_t));
    ancestors[head.depth] = index;
    head.ancestors = ancestors;
}

} // namespace

void wasmEngineInit(WasmEngine* engine) {
    engine->references.storeRelaxed(1);
    prMutexInit(&engine->mutex);
}

void wasmEngineReset(WasmEngine* engine) {
    for (uint32_t c = 0; c < kWasmTypeChunks && engine->chunks[c] != nullptr; ++c) {
        for (uint32_t i = 0; i < kChunkSize; ++i) {
            const WasmTypeDef& def = engine->chunks[c][i];
            prMemoryFree(const_cast<PrWasmValueType*>(def.function.types));
            prMemoryFree(const_cast<WasmFieldType*>(def.fields));
            prMemoryFree(const_cast<uint32_t*>(def.function.head.ancestors));
        }
        prMemoryFree(engine->chunks[c]);
    }
    engine->keys.reset();
    engine->groups.reset();
    engine->buckets.reset();
    prMutexReset(&engine->mutex);
}

bool wasmTypesCanonicalize(WasmEngine* engine, const WasmTypeDecl* decls, uint32_t count, uint32_t* out) {
    RawArray<uint32_t> key{};
    key.push(count);
    for (uint32_t i = 0; i < count; ++i)
        appendKey(&key, decls[i]);
    uint64_t hash = prHashBytes(key.data, size_t(key.count) * sizeof(uint32_t), 0);

    WasmEngine& r = *engine;
    prMutexLock(&r.mutex);
    uint32_t first = kNoGroup;
    if (r.buckets.count != 0) {
        uint32_t mask = r.buckets.count - 1;
        for (uint32_t at = uint32_t(hash) & mask; r.buckets.data[at] != kNoGroup; at = (at + 1) & mask) {
            const WasmTypeGroup& group = r.groups.data[r.buckets.data[at]];
            if (group.hash == hash && group.keySize == key.count &&
                    prMemEquals(r.keys.data + group.keyStart, key.data, size_t(key.count) * sizeof(uint32_t))) {
                first = group.first;
                break;
            }
        }
    }
    bool ok = true;
    if (first == kNoGroup) {
        ok = r.typeCount + count <= kWasmMaxCanonicalTypes;
        if (ok) {
            first = r.typeCount;
            for (uint32_t i = 0; i < count; ++i)
                define(r, first + i, decls[i], first);
            r.typeCount += count;
            // A field's hierarchy may be a later type's of the group, so it is known once the group is.
            for (uint32_t i = 0; i < count; ++i) {
                WasmTypeDef* def = slot(r, first + i);
                for (uint32_t f = 0; f < def->fieldCount; ++f)
                    const_cast<WasmFieldType*>(def->fields)[f].traced = wasmValueTypeTrace(&r, def->fields[f].type);
            }
            r.groups.push({.hash = hash, .keyStart = r.keys.count, .keySize = key.count, .first = first});
            r.keys.append(key.data, key.count);
            // The table stays at most half full.
            if (r.groups.count * 2 > r.buckets.count) {
                uint32_t size = r.buckets.count == 0 ? 64 : r.buckets.count * 2;
                r.buckets.reset();
                r.buckets.resize(size);
                prMemFill(r.buckets.data, 0xff, size_t(size) * sizeof(uint32_t));
                for (uint32_t g = 0; g < r.groups.count; ++g)
                    insertBucket(r, g);
            } else {
                insertBucket(r, r.groups.count - 1);
            }
        }
    }
    prMutexUnlock(&r.mutex);
    key.reset();
    if (!ok)
        return false;
    for (uint32_t i = 0; i < count; ++i)
        out[i] = first + i;
    return true;
}

const WasmTypeDef* wasmTypeDef(const WasmEngine* engine, uint32_t index) {
    const WasmTypeDef* chunk = engine->chunks[index >> kWasmTypeChunkBits];
    PR_ASSERT(chunk != nullptr);
    return &chunk[index & (kChunkSize - 1)];
}

bool wasmHeapTypeMatches(const WasmEngine* engine, PrWasmHeapType a, PrWasmHeapType b) {
    if (a == b)
        return true;
    if (a >= kPrWasmHeapTypeConcrete) {
        const WasmTypeDef* def = wasmHeapTypeDef(engine, a);
        if (b >= kPrWasmHeapTypeConcrete)
            return wasmTypeIsSubtype(wasmTypeHead(def), wasmTypeHead(wasmHeapTypeDef(engine, b)));
        switch (def->kind) {
            case WasmTypeKind_Func:
                return b == PrWasmHeapType_Func;
            case WasmTypeKind_Struct:
                return b == PrWasmHeapType_Struct || b == PrWasmHeapType_Eq || b == PrWasmHeapType_Any;
            default:
                return b == PrWasmHeapType_Array || b == PrWasmHeapType_Eq || b == PrWasmHeapType_Any;
        }
    }
    // A bottom type matches every type of its hierarchy.
    if (a == wasmHeapTypeBottom(engine, a))
        return wasmHeapTypeTop(engine, a) == wasmHeapTypeTop(engine, b);
    switch (a) {
        case PrWasmHeapType_I31:
        case PrWasmHeapType_Struct:
        case PrWasmHeapType_Array:
            return b == PrWasmHeapType_Eq || b == PrWasmHeapType_Any;
        case PrWasmHeapType_Eq:
            return b == PrWasmHeapType_Any;
        default:
            return false;
    }
}

bool wasmValueTypeMatches(const WasmEngine* engine, PrWasmValueType a, PrWasmValueType b) {
    if (a == b)
        return true;
    if (!prWasmValueTypeIsReference(a) || !prWasmValueTypeIsReference(b))
        return false;
    if (prWasmRefTypeIsNullable(a) && !prWasmRefTypeIsNullable(b))
        return false;
    return wasmHeapTypeMatches(engine, prWasmRefTypeHeap(a), prWasmRefTypeHeap(b));
}

PrWasmHeapType wasmHeapTypeTop(const WasmEngine* engine, PrWasmHeapType heap) {
    if (heap >= kPrWasmHeapTypeConcrete)
        return wasmHeapTypeDef(engine, heap)->kind == WasmTypeKind_Func ? PrWasmHeapType_Func : PrWasmHeapType_Any;
    switch (heap) {
        case PrWasmHeapType_Func:
        case PrWasmHeapType_NoFunc:
            return PrWasmHeapType_Func;
        case PrWasmHeapType_Extern:
        case PrWasmHeapType_NoExtern:
            return PrWasmHeapType_Extern;
        case PrWasmHeapType_Exn:
        case PrWasmHeapType_NoExn:
            return PrWasmHeapType_Exn;
        default:
            return PrWasmHeapType_Any;
    }
}

PrWasmHeapType wasmHeapTypeBottom(const WasmEngine* engine, PrWasmHeapType heap) {
    switch (wasmHeapTypeTop(engine, heap)) {
        case PrWasmHeapType_Func:
            return PrWasmHeapType_NoFunc;
        case PrWasmHeapType_Extern:
            return PrWasmHeapType_NoExtern;
        case PrWasmHeapType_Exn:
            return PrWasmHeapType_NoExn;
        default:
            return PrWasmHeapType_None;
    }
}

WasmTrace wasmValueTypeTrace(const WasmEngine* engine, PrWasmValueType type) {
    if (!prWasmValueTypeIsReference(type))
        return WasmTrace_None;
    PrWasmHeapType top = wasmHeapTypeTop(engine, prWasmRefTypeHeap(type));
    return top == PrWasmHeapType_Func ? WasmTrace_Func : WasmTrace_Ref;
}

} // namespace pr_impl
