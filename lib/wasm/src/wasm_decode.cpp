// Modules: the binary format's sections, decoded and validated into a module, and the reader that they are read with.

#include "wasm/src/wasm_decode.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/utf8.h"

#include "wasm/src/wasm_compile.h"

namespace pr_impl {

namespace {

// The ids of the sections. Custom sections may appear anywhere, and the others in the order of sectionRank.
constexpr uint8_t kSectionCustom = 0;
constexpr uint8_t kSectionType = 1;
constexpr uint8_t kSectionImport = 2;
constexpr uint8_t kSectionFunction = 3;
constexpr uint8_t kSectionTable = 4;
constexpr uint8_t kSectionMemory = 5;
constexpr uint8_t kSectionGlobal = 6;
constexpr uint8_t kSectionExport = 7;
constexpr uint8_t kSectionStart = 8;
constexpr uint8_t kSectionElement = 9;
constexpr uint8_t kSectionCode = 10;
constexpr uint8_t kSectionData = 11;
constexpr uint8_t kSectionDataCount = 12;
constexpr uint8_t kSectionTag = 13;

// The rank of each section's id in the order of the binary format, or 0 for an id that is no section.
uint8_t sectionRank(uint8_t id) {
    switch (id) {
        case kSectionType:
            return 1;
        case kSectionImport:
            return 2;
        case kSectionFunction:
            return 3;
        case kSectionTable:
            return 4;
        case kSectionMemory:
            return 5;
        case kSectionTag:
            return 6;
        case kSectionGlobal:
            return 7;
        case kSectionExport:
            return 8;
        case kSectionStart:
            return 9;
        case kSectionElement:
            return 10;
        case kSectionDataCount:
            return 11;
        case kSectionCode:
            return 12;
        case kSectionData:
            return 13;
        default:
            return 0;
    }
}

// The state of decoding one module.
struct Decoder {
    WasmModule* module;
    WasmReader reader;
    RawArray<uint8_t> refs;     // by function: 1 if ref.func may name it
    bool hasDataCount;
    uint32_t dataCount;
    bool hasCode;
    bool hasData;
    RawArray<PrWasmValueType> constStack;   // the operands' types of the constant expression being read
};

// Fails with NotSupported if `count` more of something past `existing` would pass the engine's limit of it.
bool withinLimit(WasmReader* reader, uint64_t existing, uint64_t count, uint64_t limit, const char* message) {
    if (reader->failed())
        return false;
    if (existing + count > limit)
        return reader->fail(message, PrStatus_NotSupported);
    return true;
}

bool readLimits(WasmReader* reader, bool memory, PrWasmLimits* limits) {
    uint8_t flags = reader->byte();
    if (reader->failed())
        return false;
    if (memory && (flags == 0x02 || flags == 0x03))
        return reader->fail("shared memories are not supported", PrStatus_NotSupported);
    if ((flags & ~0x01) == 0x04)
        return reader->fail("64-bit addresses are not supported", PrStatus_NotSupported);
    if (flags > 0x01)
        return reader->fail("malformed limits flags");
    limits->min = reader->varU32();
    limits->hasMax = flags == 0x01;
    limits->max = limits->hasMax ? reader->varU32() : 0;
    if (reader->failed())
        return false;
    if (memory && (limits->min > kPrWasmMaxPages || (limits->hasMax && limits->max > kPrWasmMaxPages)))
        return reader->fail("memory size must be at most 65536 pages (4GiB)");
    if (limits->hasMax && limits->min > limits->max)
        return reader->fail("size minimum must not be greater than maximum");
    return true;
}

// The types that a value type may name: the module's types before `groupStart` by their canonical indices, and those of
// the recursive group up to `groupEnd` by their places in it.
struct TypeScope {
    const WasmModule* module;
    uint32_t groupStart;
    uint32_t groupEnd;
};

// Reads a heap type of the binary format: an abstract one's code as a negative s33, or a type's index.
PrWasmHeapType readHeapType(WasmReader* reader, const TypeScope& scope) {
    int64_t code = reader->varS33();
    if (reader->failed())
        return 0;
    if (code < 0) {
        uint32_t abstract = uint32_t(code & 0x7f);
        if (abstract < PrWasmHeapType_Exn || abstract > PrWasmHeapType_NoExn) {
            reader->fail("malformed heap type");
            return 0;
        }
        return abstract;
    }
    uint64_t index = uint64_t(code);
    if (index < scope.groupStart)
        return wasmHeapTypeOf(scope.module->types.data[index]);
    if (index < scope.groupEnd)
        return kWasmRecHeapType + uint32_t(index - scope.groupStart);
    reader->fail("unknown type");
    return 0;
}

PrWasmValueType readValueType(WasmReader* reader, const TypeScope& scope) {
    uint8_t code = reader->byte();
    switch (code) {
        case PrWasmValueType_I32:
        case PrWasmValueType_I64:
        case PrWasmValueType_F32:
        case PrWasmValueType_F64:
            return code;
        case 0x7b:
            return PrWasmValueType_V128;
        case PrWasmValueType_NullableRef:
        case PrWasmValueType_Ref: {
            PrWasmHeapType heap = readHeapType(reader, scope);
            return reader->failed() ? PrWasmValueType_None : prWasmRefType(heap, code == PrWasmValueType_NullableRef);
        }
        default:
            // A nullable reference to an abstract heap type is written as the heap type's code alone.
            if (code >= PrWasmHeapType_Exn && code <= PrWasmHeapType_NoExn)
                return prWasmRefType(code, true);
            if (!reader->failed())
                reader->fail("malformed value type");
            return PrWasmValueType_None;
    }
}

TypeScope moduleScope(const WasmModule* module) {
    return {.module = module, .groupStart = module->types.count, .groupEnd = module->types.count};
}

PrWasmValueType readRefType(WasmReader* reader, const WasmModule* module) {
    PrWasmValueType type = wasmReadValueType(reader, module);
    if (!reader->failed() && !prWasmValueTypeIsReference(type))
        reader->fail("malformed reference type");
    return type;
}

bool readTableType(WasmReader* reader, const WasmModule* module, PrWasmTableType* type) {
    type->element = readRefType(reader, module);
    return !reader->failed() && readLimits(reader, false, &type->limits) &&
        withinLimit(reader, 0, type->limits.min, kPrWasmMaxTableElements, "table is too large");
}

bool readGlobalType(WasmReader* reader, const WasmModule* module, PrWasmGlobalType* type) {
    type->value = wasmReadValueType(reader, module);
    uint8_t mutability = reader->byte();
    if (reader->failed())
        return false;
    if (mutability > 1)
        return reader->fail("malformed mutability");
    type->isMutable = mutability == 1;
    return true;
}

// The value type that a field's storage type holds on the stack: i32 for a packed one.
PrWasmValueType unpackedField(const WasmFieldType& field) {
    return field.packed != WasmPacked_None ? PrWasmValueType_I32 : field.type;
}

// Reads the instruction of the 0xfb prefix of a constant expression, after the prefix, and pops its operands from
// `stack`: an allocation, ref.i31, or a conversion between any and extern. Writes its result's type to `type`.
bool readConstGc(WasmReader* reader, const WasmModule* module, const PrWasmValueType* stack, uint32_t* height,
        WasmConstOp* op, PrWasmValueType* type) {
    const WasmEngine* engine = module->engine;
    uint32_t code = reader->varU32();
    if (reader->failed())
        return false;
    auto pop = [&](PrWasmValueType expected) {
        if (*height == 0 || !wasmValueTypeMatches(engine, stack[*height - 1], expected))
            return reader->fail("type mismatch");
        --*height;
        return true;
    };
    uint32_t count = 0;
    switch (code) {
        case 0:
        case 1:
        case 6:
        case 7:
        case 8: {
            op->index = reader->varU32();
            if (code == 8)
                count = reader->varU32();
            if (reader->failed())
                return false;
            if (count > kWasmMaxFixedOperands)
                return reader->fail("array.new_fixed has too many operands", PrStatus_NotSupported);
            if (op->index >= module->types.count)
                return reader->fail("unknown type");
            const WasmTypeDef* def = wasmModuleType(module, op->index);
            if (def->kind != (code <= 1 ? WasmTypeKind_Struct : WasmTypeKind_Array))
                return reader->fail("type mismatch");
            if (code == 0) {
                for (uint32_t i = def->fieldCount; i-- > 0;) {
                    if (!pop(unpackedField(def->fields[i])))
                        return false;
                }
            } else if (code == 1 || code == 7) {
                for (uint32_t i = 0; i < def->fieldCount; ++i) {
                    if (!wasmValueTypeIsDefaultable(def->fields[i].type))
                        return reader->fail("type is not defaultable");
                }
                if (code == 7 && !pop(PrWasmValueType_I32))
                    return false;
            } else if (code == 6) {
                if (!pop(PrWasmValueType_I32) || !pop(unpackedField(def->fields[0])))
                    return false;
            } else {
                for (uint32_t i = 0; i < count; ++i) {
                    if (!pop(unpackedField(def->fields[0])))
                        return false;
                }
            }
            *type = prWasmRefType(wasmHeapTypeOf(module->types.data[op->index]), false);
            break;
        }
        case 26:
        case 27: {
            PrWasmHeapType from = code == 26 ? PrWasmHeapType_Extern : PrWasmHeapType_Any;
            bool nullable = *height != 0 && prWasmRefTypeIsNullable(stack[*height - 1]);
            if (!pop(prWasmRefType(from, true)))
                return false;
            *type = prWasmRefType(code == 26 ? PrWasmHeapType_Any : PrWasmHeapType_Extern, nullable);
            break;
        }
        case 28:
            if (!pop(PrWasmValueType_I32))
                return false;
            *type = prWasmRefType(PrWasmHeapType_I31, false);
            break;
        default:
            return reader->fail("constant expression required");
    }
    op->value = wasmConstGcValue(code, count);
    return true;
}

// Reads a constant expression of `expected`, whose global.get may name the first `globals` globals.
bool readConstExpr(Decoder* d, PrWasmValueType expected, uint32_t globals, WasmConstExpr* expr) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    expr->first = module->constOps.count;
    expr->height = 0;
    RawArray<PrWasmValueType>& stack = d->constStack;
    stack.clear();
    uint32_t height = 0;
    for (;;) {
        uint8_t opcode = reader->byte();
        if (reader->failed())
            return false;
        if (opcode == 0x0b)
            break;
        WasmConstOp op = {.opcode = opcode};
        PrWasmValueType type = PrWasmValueType_None;
        switch (opcode) {
            case 0x41:
                op.value = uint32_t(reader->varS32());
                type = PrWasmValueType_I32;
                break;
            case 0x42:
                op.value = uint64_t(reader->varS64());
                type = PrWasmValueType_I64;
                break;
            case 0x43:
                op.value = reader->fixedU32();
                type = PrWasmValueType_F32;
                break;
            case 0x44:
                op.value = reader->fixedU64();
                type = PrWasmValueType_F64;
                break;
            case 0xd0:
                type = prWasmRefType(wasmReadHeapType(reader, module), true);
                break;
            case 0xd2:
                op.index = reader->varU32();
                if (!reader->failed() && op.index >= module->functions.count)
                    return reader->fail("unknown function");
                if (reader->failed())
                    break;
                d->refs.data[op.index] = 1;
                type = prWasmRefType(wasmHeapTypeOf(module->types.data[module->functions.data[op.index]]), false);
                break;
            case 0x23:
                op.index = reader->varU32();
                if (reader->failed())
                    return false;
                if (op.index >= globals)
                    return reader->fail("unknown global");
                if (module->globals.data[op.index].type.isMutable)
                    return reader->fail("constant expression required");
                type = module->globals.data[op.index].type.value;
                break;
            case 0x6a:
            case 0x6b:
            case 0x6c:
            case 0x7c:
            case 0x7d:
            case 0x7e: {
                type = opcode <= 0x6c ? PrWasmValueType_I32 : PrWasmValueType_I64;
                if (height < 2 || stack.data[height - 1] != type || stack.data[height - 2] != type)
                    return reader->fail("type mismatch");
                height -= 2;
                break;
            }
            case 0xfb:
                if (!readConstGc(reader, module, stack.data, &height, &op, &type))
                    return false;
                break;
            case 0xfd:
                // v128.const, the one vector instruction that is constant.
                if (reader->varU32() != 0x0c && !reader->failed())
                    return reader->fail("constant expression required");
                op.value = reader->fixedU64();
                op.high = reader->fixedU64();
                type = PrWasmValueType_V128;
                break;
            default:
                return reader->fail("constant expression required");
        }
        if (reader->failed())
            return false;
        stack.resize(height);
        stack.push(type);
        ++height;
        if (height > expr->height)
            expr->height = height;
        op.traced = wasmValueTypeTrace(module->engine, type);
        module->constOps.push(op);
    }
    if (height != 1 || !wasmValueTypeMatches(module->engine, stack.data[0], expected))
        return reader->fail("type mismatch");
    expr->count = module->constOps.count - expr->first;
    return true;
}

// Reads a field's type: its storage type, a value type or a packed one, and its mutability.
bool readFieldType(WasmReader* reader, const TypeScope& scope, WasmFieldType* field) {
    *field = {};
    uint8_t next = reader->at < reader->end ? reader->data[reader->at] : 0;
    if (next == 0x78 || next == 0x77) {
        reader->byte();
        field->type = PrWasmValueType_I32;
        field->packed = next == 0x78 ? WasmPacked_I8 : WasmPacked_I16;
    } else {
        field->type = readValueType(reader, scope);
    }
    uint8_t mutability = reader->byte();
    if (reader->failed())
        return false;
    if (mutability > 1)
        return reader->fail("malformed mutability");
    field->isMutable = mutability == 1;
    return true;
}

// Reads a composite type (wasm-core-2/#syntax-comptype): a function's, a struct's or an array's.
bool readCompositeType(WasmReader* reader, const TypeScope& scope, uint8_t form, WasmTypeDecl* decl) {
    switch (form) {
        case 0x60: {
            decl->kind = WasmTypeKind_Func;
            uint32_t params = reader->varU32();
            if (!withinLimit(reader, 0, params, kWasmMaxParams, "too many parameters"))
                return false;
            for (uint32_t p = 0; p < params && !reader->failed(); ++p)
                decl->values.push(readValueType(reader, scope));
            decl->paramCount = params;
            uint32_t results = reader->varU32();
            if (!withinLimit(reader, 0, results, kWasmMaxResults, "too many results"))
                return false;
            for (uint32_t r = 0; r < results && !reader->failed(); ++r)
                decl->values.push(readValueType(reader, scope));
            return !reader->failed();
        }
        case 0x5f: {
            decl->kind = WasmTypeKind_Struct;
            uint32_t fields = reader->varU32();
            if (!withinLimit(reader, 0, fields, kWasmMaxStructFields, "too many fields"))
                return false;
            for (uint32_t f = 0; f < fields && !reader->failed(); ++f)
                readFieldType(reader, scope, &decl->fields.emplace());
            return !reader->failed();
        }
        case 0x5e:
            decl->kind = WasmTypeKind_Array;
            return readFieldType(reader, scope, &decl->fields.emplace());
        default:
            return reader->fail("malformed composite type");
    }
}

// Reads a subtype (wasm-core-2/#syntax-subtype) of the group, whose index in the module is `index`: final or not, with
// at most one supertype that a type before it declares.
bool readSubType(WasmReader* reader, const TypeScope& scope, uint32_t index, WasmTypeDecl* decl) {
    uint8_t form = reader->byte();
    if (reader->failed())
        return false;
    decl->isFinal = true;
    if (form == 0x50 || form == 0x4f) {
        decl->isFinal = form == 0x4f;
        uint32_t supers = reader->varU32();
        if (reader->failed())
            return false;
        if (supers > 1)
            return reader->fail("multiple supertypes");
        if (supers == 1) {
            uint32_t super = reader->varU32();
            if (reader->failed())
                return false;
            if (super >= index)
                return reader->fail("unknown type");
            if (super < scope.groupStart)
                decl->supertype = wasmHeapTypeOf(scope.module->types.data[super]);
            else
                decl->supertype = kWasmRecHeapType + (super - scope.groupStart);
        }
        form = reader->byte();
        if (reader->failed())
            return false;
    }
    return readCompositeType(reader, scope, form, decl);
}

// Returns true if field `a` of a subtype matches field `b` of its supertype: the same mutability, and a mutable field's
// same storage type or an immutable one's matching type.
bool fieldMatches(const WasmEngine* engine, const WasmFieldType& a, const WasmFieldType& b) {
    if (a.isMutable != b.isMutable || a.packed != b.packed)
        return false;
    return a.isMutable ? a.type == b.type : wasmValueTypeMatches(engine, a.type, b.type);
}

// Checks that a type that declares a supertype matches it (wasm-core-2/#subtyping), once both are canonical.
bool checkSubtype(WasmReader* reader, const WasmEngine* engine, const WasmTypeDef* type) {
    const WasmTypeHead* head = wasmTypeHead(type);
    if (head->depth == 0)
        return true;
    const WasmTypeDef* super = wasmTypeDef(engine, head->ancestors[head->depth - 1]);
    if (super->isFinal || super->kind != type->kind)
        return reader->fail("sub type does not match its supertype");
    if (head->depth > kWasmMaxSubtypeDepth)
        return reader->fail("subtype hierarchy too deep");
    bool matches = true;
    if (type->kind == WasmTypeKind_Func) {
        const PrWasmFuncType& a = type->function;
        const PrWasmFuncType& b = super->function;
        matches = a.paramCount == b.paramCount && a.resultCount == b.resultCount;
        // Parameters are contravariant and results covariant.
        for (uint32_t i = 0; matches && i < a.paramCount; ++i)
            matches = wasmValueTypeMatches(engine, b.types[i], a.types[i]);
        for (uint32_t i = a.paramCount; matches && i < a.paramCount + a.resultCount; ++i)
            matches = wasmValueTypeMatches(engine, a.types[i], b.types[i]);
    } else {
        // A struct may add fields after its supertype's.
        matches = type->fieldCount >= super->fieldCount;
        for (uint32_t i = 0; matches && i < super->fieldCount; ++i)
            matches = fieldMatches(engine, type->fields[i], super->fields[i]);
    }
    return matches || reader->fail("sub type does not match its supertype");
}

bool readTypes(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (!withinLimit(reader, 0, count, kWasmMaxRecGroups, "too many recursion groups"))
        return false;
    RawArray<WasmTypeDecl> decls{};
    RawArray<uint32_t> canonical{};
    RawArray<uint32_t> depths{};
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        // A recursive group, or a type alone, which is a group of one.
        uint32_t size = 1;
        if (reader->at < reader->end && reader->data[reader->at] == 0x4e) {
            reader->byte();
            size = reader->varU32();
        }
        if (reader->failed())
            break;
        if (size > kWasmMaxTypes - module->types.count) {
            reader->fail("too many types", PrStatus_NotSupported);
            break;
        }
        TypeScope scope = {.module = module, .groupStart = module->types.count, .groupEnd = module->types.count + size};
        for (uint32_t t = 0; t < decls.count; ++t) {
            decls.data[t].values.reset();
            decls.data[t].fields.reset();
        }
        decls.count = 0;
        for (uint32_t t = 0; t < size && !reader->failed(); ++t) {
            WasmTypeDecl& decl = decls.emplace();
            decl = {};
            readSubType(reader, scope, scope.groupStart + t, &decl);
        }
        if (reader->failed())
            break;
        // A supertype precedes its subtypes, so each type's depth follows from its supertype's, and a hierarchy too
        // deep fails before canonicalizing gives each type the list of its ancestors.
        depths.resize(size);
        for (uint32_t t = 0; t < size && !reader->failed(); ++t) {
            PrWasmHeapType super = decls.data[t].supertype;
            uint32_t depth = 0;
            if (super >= kWasmRecHeapType)
                depth = depths.data[super - kWasmRecHeapType] + 1;
            else if (super != 0)
                depth = wasmTypeHead(wasmTypeDef(module->engine, super - kPrWasmHeapTypeConcrete))->depth + 1;
            depths.data[t] = depth;
            if (depth > kWasmMaxSubtypeDepth)
                reader->fail("subtype hierarchy too deep");
        }
        if (reader->failed())
            break;
        canonical.resize(size);
        if (!wasmTypesCanonicalize(module->engine, decls.data, size, canonical.data)) {
            reader->fail("too many types", PrStatus_NotSupported);
            break;
        }
        module->types.append(canonical.data, size);
        for (uint32_t t = 0; t < size && !reader->failed(); ++t)
            checkSubtype(reader, module->engine, wasmTypeDef(module->engine, canonical.data[t]));
    }
    for (uint32_t t = 0; t < decls.count; ++t) {
        decls.data[t].values.reset();
        decls.data[t].fields.reset();
    }
    decls.reset();
    canonical.reset();
    depths.reset();
    return !reader->failed();
}

// Reads a type index that names a function type.
bool readFuncTypeIndex(WasmReader* reader, const WasmModule* module, uint32_t* out) {
    *out = reader->varU32();
    if (reader->failed())
        return false;
    if (*out >= module->types.count)
        return reader->fail("unknown type");
    if (wasmModuleType(module, *out)->kind != WasmTypeKind_Func)
        return reader->fail("type mismatch");
    return true;
}

// Reads a tag's type (wasm-core-2/#binary-tagtype): its attribute, which is 0, and a function type without results.
bool readTagType(WasmReader* reader, const WasmModule* module, uint32_t* out) {
    uint8_t attribute = reader->byte();
    if (reader->failed())
        return false;
    if (attribute != 0)
        return reader->fail("malformed tag attribute");
    if (!readFuncTypeIndex(reader, module, out))
        return false;
    if (wasmModuleType(module, *out)->function.resultCount != 0)
        return reader->fail("non-empty tag result type");
    return true;
}

bool readTags(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (!withinLimit(reader, 0, count, kWasmMaxTags, "too many tags"))
        return false;
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        uint32_t type = 0;
        if (readTagType(reader, module, &type))
            module->tags.push(type);
    }
    return !reader->failed();
}

bool readImports(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (!withinLimit(reader, 0, count, kWasmMaxImports, "too many imports"))
        return false;
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        PrWasmImport import = {};
        import.module = reader->name();
        import.name = reader->name();
        import.type.kind = reader->byte();
        if (reader->failed())
            break;
        switch (import.type.kind) {
            case PrWasmExternKind_Function: {
                uint32_t type = 0;
                if (!readFuncTypeIndex(reader, module, &type))
                    break;
                import.type.function = &wasmModuleType(module, type)->function;
                module->functions.push(type);
                ++module->importedFunctions;
                break;
            }
            case PrWasmExternKind_Table: {
                if (!readTableType(reader, module, &import.type.table))
                    break;
                module->tables.push({.type = import.type.table});
                ++module->importedTables;
                break;
            }
            case PrWasmExternKind_Memory: {
                if (!readLimits(reader, true, &import.type.memory))
                    break;
                module->memories.push(import.type.memory);
                ++module->importedMemories;
                break;
            }
            case PrWasmExternKind_Global: {
                if (!readGlobalType(reader, module, &import.type.global))
                    break;
                module->globals.push({.type = import.type.global});
                ++module->importedGlobals;
                break;
            }
            case PrWasmExternKind_Tag: {
                uint32_t type = 0;
                if (!readTagType(reader, module, &type))
                    break;
                import.type.function = &wasmModuleType(module, type)->function;
                module->tags.push(type);
                ++module->importedTags;
                break;
            }
            default:
                return reader->fail("malformed import kind");
        }
        module->imports.push(import);
    }
    return !reader->failed();
}

bool readFunctions(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (!withinLimit(reader, 0, count, kWasmMaxFunctions, "too many functions"))
        return false;
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        uint32_t type = 0;
        if (readFuncTypeIndex(reader, module, &type))
            module->functions.push(type);
    }
    return !reader->failed();
}

bool readTables(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (!withinLimit(reader, module->tables.count, count, kWasmMaxTables, "too many tables"))
        return false;
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        WasmTableRecord table = {};
        bool hasInit = reader->at < reader->end && reader->data[reader->at] == 0x40;
        if (hasInit) {
            reader->byte();
            if (reader->byte() != 0x00)
                return reader->fail("malformed table");
        }
        if (!readTableType(reader, module, &table.type))
            break;
        if (hasInit && !readConstExpr(d, table.type.element, module->importedGlobals, &table.init))
            break;
        // A table of references that have no default value starts with the elements that its expression gives.
        if (!hasInit && !wasmValueTypeIsDefaultable(table.type.element))
            return reader->fail("type mismatch");
        module->tables.push(table);
    }
    return !reader->failed();
}

bool readMemories(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        PrWasmLimits limits = {};
        if (!readLimits(reader, true, &limits))
            break;
        module->memories.push(limits);
    }
    if (!reader->failed() && module->memories.count > 1)
        return reader->fail("multiple memories are not supported", PrStatus_NotSupported);
    return !reader->failed();
}

bool readGlobals(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (!withinLimit(reader, 0, count, kWasmMaxGlobals, "too many globals"))
        return false;
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        WasmGlobalRecord global = {};
        if (!readGlobalType(reader, module, &global.type))
            break;
        if (!readConstExpr(d, global.type.value, module->globals.count, &global.init))
            break;
        module->globals.push(global);
    }
    return !reader->failed();
}

// The number of objects of an export's kind, or 0 for a kind that is none.
uint32_t externCount(const WasmModule* module, uint8_t kind) {
    switch (kind) {
        case PrWasmExternKind_Function:
            return module->functions.count;
        case PrWasmExternKind_Table:
            return module->tables.count;
        case PrWasmExternKind_Memory:
            return module->memories.count;
        case PrWasmExternKind_Global:
            return module->globals.count;
        case PrWasmExternKind_Tag:
            return module->tags.count;
        default:
            return 0;
    }
}

// The message for an index past the objects of an export's kind.
const char* unknownExtern(uint8_t kind) {
    switch (kind) {
        case PrWasmExternKind_Function:
            return "unknown function";
        case PrWasmExternKind_Table:
            return "unknown table";
        case PrWasmExternKind_Memory:
            return "unknown memory";
        case PrWasmExternKind_Tag:
            return "unknown tag";
        default:
            return "unknown global";
    }
}

bool readExports(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (!withinLimit(reader, 0, count, kWasmMaxExports, "too many exports"))
        return false;

    // Names are checked for duplicates in a table of export indices, open-addressed by the names' hashes.
    uint32_t buckets = 16;
    while (buckets < count * 2)
        buckets *= 2;
    RawArray<uint32_t> table{};
    table.resize(buckets);
    prMemFill(table.data, 0xff, size_t(buckets) * sizeof(uint32_t));

    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        WasmExportRecord record = {};
        record.name = reader->name();
        record.kind = reader->byte();
        record.index = reader->varU32();
        if (reader->failed())
            break;
        if (record.kind > PrWasmExternKind_Tag) {
            reader->fail("malformed export kind");
            break;
        }
        if (record.index >= externCount(module, record.kind)) {
            reader->fail(unknownExtern(record.kind));
            break;
        }
        uint32_t slot = uint32_t(prHashString(record.name, 0)) & (buckets - 1);
        bool duplicate = false;
        while (table.data[slot] != kWasmNone) {
            if (module->exports.data[table.data[slot]].name == record.name) {
                duplicate = true;
                break;
            }
            slot = (slot + 1) & (buckets - 1);
        }
        if (duplicate) {
            reader->fail("duplicate export name");
            break;
        }
        table.data[slot] = module->exports.count;
        if (record.kind == PrWasmExternKind_Function)
            d->refs.data[record.index] = 1;
        module->exports.push(record);
    }
    table.reset();
    return !reader->failed();
}

bool readStart(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t start = reader->varU32();
    if (reader->failed())
        return false;
    if (start >= module->functions.count)
        return reader->fail("unknown function");
    const PrWasmFuncType* type = wasmModuleFunctionType(module, start);
    if (type->paramCount != 0 || type->resultCount != 0)
        return reader->fail("start function");
    module->start = start;
    return true;
}

bool readElements(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        uint32_t flags = reader->varU32();
        if (reader->failed())
            break;
        if (flags > 7)
            return reader->fail("malformed elements segment kind");
        bool active = (flags & 0x01) == 0;
        bool explicitTable = (flags & 0x02) != 0;
        bool expressions = (flags & 0x04) != 0;
        // Without a type of its own, a segment of function indices holds references to functions, none of them null,
        // and a segment of expressions funcrefs.
        WasmElemRecord elem = {};
        elem.type = expressions ? PrWasmValueType_FuncRef : prWasmRefType(PrWasmHeapType_Func, false);
        elem.mode = WasmSegmentMode_Active;
        if (!active)
            elem.mode = explicitTable ? WasmSegmentMode_Declarative : WasmSegmentMode_Passive;
        if (active) {
            elem.table = explicitTable ? reader->varU32() : 0;
            if (reader->failed())
                break;
            if (elem.table >= module->tables.count)
                return reader->fail("unknown table");
            if (!readConstExpr(d, PrWasmValueType_I32, module->globals.count, &elem.offset))
                break;
        }
        if (!active || explicitTable) {
            if (expressions) {
                elem.type = readRefType(reader, module);
            } else if (reader->byte() != 0x00) {
                return reader->fail("malformed element kind");
            }
        }
        if (reader->failed())
            break;
        if (active && !wasmValueTypeMatches(module->engine, elem.type, module->tables.data[elem.table].type.element))
            return reader->fail("type mismatch");
        elem.first = module->elemItems.count;
        elem.count = reader->varU32();
        if (!withinLimit(reader, 0, elem.count, kWasmMaxSegmentElements, "element segment is too large"))
            break;
        for (uint32_t item = 0; item < elem.count && !reader->failed(); ++item) {
            WasmConstExpr expr = {};
            if (expressions) {
                if (!readConstExpr(d, elem.type, module->globals.count, &expr))
                    break;
            } else {
                uint32_t function = reader->varU32();
                if (reader->failed())
                    break;
                if (function >= module->functions.count)
                    return reader->fail("unknown function");
                d->refs.data[function] = 1;
                expr.first = module->constOps.count;
                expr.count = 1;
                module->constOps.push({.opcode = 0xd2, .index = function});
            }
            module->elemItems.push(expr);
        }
        module->elems.push(elem);
    }
    return !reader->failed();
}

bool readCode(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (reader->failed())
        return false;
    uint32_t defined = module->functions.count - module->importedFunctions;
    if (count != defined)
        return reader->fail("function and code section have inconsistent lengths");
    d->hasCode = true;
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        uint32_t size = reader->varU32();
        if (!withinLimit(reader, 0, size, kWasmMaxBodyBytes, "function body is too large"))
            break;
        if (size > reader->end - reader->at)
            return reader->fail("unexpected end of section or function");
        size_t sectionEnd = reader->end;
        reader->end = reader->at + size;
        if (!wasmCompileFunction(module, module->importedFunctions + i, reader, d->refs, d->hasDataCount, d->dataCount))
            break;
        if (!reader->atEnd())
            return reader->fail("section size mismatch");
        reader->end = sectionEnd;
    }
    return !reader->failed();
}

bool readData(Decoder* d) {
    WasmReader* reader = &d->reader;
    WasmModule* module = d->module;
    uint32_t count = reader->varU32();
    if (reader->failed())
        return false;
    if (d->hasDataCount && count != d->dataCount)
        return reader->fail("data count and data section have inconsistent lengths");
    if (!withinLimit(reader, 0, count, kWasmMaxDataSegments, "too many data segments"))
        return false;
    d->hasData = true;
    for (uint32_t i = 0; i < count && !reader->failed(); ++i) {
        uint32_t flags = reader->varU32();
        if (reader->failed())
            break;
        if (flags > 2)
            return reader->fail("malformed data segment kind");
        WasmDataRecord data = {};
        data.mode = flags == 1 ? WasmSegmentMode_Passive : WasmSegmentMode_Active;
        if (flags != 1) {
            data.memory = flags == 2 ? reader->varU32() : 0;
            if (reader->failed())
                break;
            if (data.memory >= module->memories.count)
                return reader->fail("unknown memory");
            if (!readConstExpr(d, PrWasmValueType_I32, module->globals.count, &data.offset))
                break;
        }
        data.size = reader->varU32();
        const uint8_t* bytes = reader->bytes(data.size);
        if (bytes == nullptr)
            break;
        data.start = uint32_t(bytes - module->bytes);
        module->datas.push(data);
    }
    return !reader->failed();
}

// Gives each function a byte in `refs`, as the imports and the function section add functions.
void growRefs(Decoder* d) {
    uint32_t old = d->refs.count;
    d->refs.resize(d->module->functions.count);
    prMemZero(d->refs.data + old, d->refs.count - old);
}

bool readSection(Decoder* d, uint8_t id) {
    switch (id) {
        case kSectionType:
            return readTypes(d);
        case kSectionImport:
            return readImports(d);
        case kSectionFunction:
            return readFunctions(d);
        case kSectionTable:
            return readTables(d);
        case kSectionMemory:
            return readMemories(d);
        case kSectionGlobal:
            return readGlobals(d);
        case kSectionExport:
            return readExports(d);
        case kSectionStart:
            return readStart(d);
        case kSectionElement:
            return readElements(d);
        case kSectionDataCount:
            d->dataCount = d->reader.varU32();
            d->hasDataCount = true;
            return !d->reader.failed();
        case kSectionCode:
            return readCode(d);
        case kSectionData:
            return readData(d);
        case kSectionTag:
            return readTags(d);
        default:
            return d->reader.fail("malformed section id");
    }
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Reading

bool WasmReader::fail(const char* message, PrStatus failure) {
    if (error == nullptr) {
        error = message;
        status = failure;
        errorAt = at;
    }
    at = end;
    return false;
}

uint8_t WasmReader::byte() {
    if (at >= end) {
        fail(at == end ? "unexpected end" : "unexpected end of section or function");
        return 0;
    }
    return data[at++];
}

uint64_t WasmReader::leb(uint32_t bits, bool isSigned) {
    uint64_t result = 0;
    uint32_t shift = 0;
    for (;;) {
        if (at >= end) {
            fail("unexpected end");
            return 0;
        }
        uint8_t b = data[at++];
        uint32_t remaining = bits - shift;
        if (remaining <= 7) {
            if ((b & 0x80) != 0) {
                fail("integer representation too long");
                return 0;
            }
            uint8_t unused = uint8_t(0x7f & ~((1u << remaining) - 1));
            if (isSigned) {
                // The bits past the value's width repeat its sign bit.
                uint8_t extension = uint8_t(0x7f & ~((1u << (remaining - 1)) - 1));
                uint8_t high = b & extension;
                if (high != 0 && high != extension) {
                    fail("integer too large");
                    return 0;
                }
            } else if ((b & unused) != 0) {
                fail("integer too large");
                return 0;
            }
            result |= uint64_t(b & 0x7f) << shift;
            shift += 7;
            break;
        }
        result |= uint64_t(b & 0x7f) << shift;
        shift += 7;
        if ((b & 0x80) == 0)
            break;
    }
    if (isSigned && shift < 64 && (result >> (shift - 1) & 1) != 0)
        result |= ~uint64_t(0) << shift;
    if (bits < 64) {
        uint64_t mask = (uint64_t(1) << bits) - 1;
        result = isSigned ? result : result & mask;
    }
    return result;
}

uint32_t WasmReader::varU32() {
    return uint32_t(leb(32, false));
}

int32_t WasmReader::varS32() {
    return int32_t(leb(32, true));
}

int64_t WasmReader::varS33() {
    return int64_t(leb(33, true));
}

int64_t WasmReader::varS64() {
    return int64_t(leb(64, true));
}

uint32_t WasmReader::fixedU32() {
    const uint8_t* at4 = bytes(4);
    return at4 == nullptr ? 0 : prMemReadLeU32(at4);
}

uint64_t WasmReader::fixedU64() {
    const uint8_t* at8 = bytes(8);
    return at8 == nullptr ? 0 : prMemReadLeU64(at8);
}

PrStringView WasmReader::name() {
    uint32_t size = varU32();
    const uint8_t* text = bytes(size);
    if (text == nullptr)
        return {};
    PrStringView view = {reinterpret_cast<const char*>(text), size};
    if (prUtf8Validate(view) != size) {
        fail("malformed UTF-8 encoding");
        return {};
    }
    return view;
}

const uint8_t* PR_NULLABLE WasmReader::bytes(size_t size) {
    if (failed())
        return nullptr;
    if (size > end - at) {
        fail("unexpected end");
        return nullptr;
    }
    const uint8_t* start = data + at;
    at += size;
    return start;
}

PrWasmValueType wasmReadValueType(WasmReader* reader, const WasmModule* module) {
    return readValueType(reader, moduleScope(module));
}

PrWasmHeapType wasmReadHeapType(WasmReader* reader, const WasmModule* module) {
    return readHeapType(reader, moduleScope(module));
}

// ---------------------------------------------------------------------------------------------------------------------
// Modules

PrStatus wasmModuleDecode(WasmModule* module, PrByteView bytes, PrRawString* PR_NULLABLE error) {
    module->size = bytes.size;
    module->bytes = static_cast<uint8_t*>(prMemoryAlloc(bytes.size != 0 ? bytes.size : 1));
    if (bytes.size != 0)
        prMemCopy(module->bytes, bytes.data, bytes.size);
    module->start = kWasmNone;

    Decoder d = {.module = module};
    d.reader = {.data = module->bytes, .at = 0, .end = bytes.size};
    WasmReader* reader = &d.reader;
    static const uint8_t kMagic[4] = {0x00, 0x61, 0x73, 0x6d};
    if (bytes.size > kWasmMaxModuleBytes)
        reader->fail("module is too large", PrStatus_NotSupported);
    else if (bytes.size < 4 || !prMemEquals(module->bytes, kMagic, 4))
        reader->fail("magic header not detected");
    else if (bytes.size < 8 || prMemReadLeU32(module->bytes + 4) != 1)
        reader->fail("unknown binary version");
    else
        reader->at = 8;

    uint8_t lastRank = 0;
    while (!reader->failed() && !reader->atEnd()) {
        uint8_t id = reader->byte();
        uint32_t size = reader->varU32();
        if (reader->failed())
            break;
        if (size > reader->end - reader->at) {
            reader->fail("section size mismatch");
            break;
        }
        size_t sectionEnd = reader->at + size;
        if (id == kSectionCustom) {
            reader->end = sectionEnd;
            PrWasmCustomSection section = {};
            section.name = reader->name();
            if (!reader->failed()) {
                section.contents = {module->bytes + reader->at, sectionEnd - reader->at};
                module->customSections.push(section);
            }
            reader->at = sectionEnd;
            reader->end = bytes.size;
            continue;
        }
        uint8_t rank = sectionRank(id);
        if (rank == 0) {
            reader->fail("malformed section id");
            break;
        }
        if (rank <= lastRank) {
            reader->fail("unexpected content after last section");
            break;
        }
        lastRank = rank;
        reader->end = sectionEnd;
        bool read = readSection(&d, id);
        growRefs(&d);
        if (!read)
            break;
        if (reader->at != sectionEnd) {
            reader->fail("section size mismatch");
            break;
        }
        reader->end = bytes.size;
    }

    if (!reader->failed()) {
        if (!d.hasCode && module->functions.count != module->importedFunctions)
            reader->fail("function and code section have inconsistent lengths");
        else if (d.hasDataCount && !d.hasData && d.dataCount != 0)
            reader->fail("data count and data section have inconsistent lengths");
    }
    d.refs.reset();
    d.constStack.reset();

    if (!reader->failed())
        return PrStatus_Ok;
    if (error != nullptr) {
        prRawStringReplace(error, reader->error);
        prRawStringAppend(error, " at byte ");
        prRawStringAppendU64(error, reader->errorAt, 10);
    }
    return reader->status;
}

void wasmModuleReset(WasmModule* module) {
    prMemoryFree(module->bytes);
    module->types.reset();
    module->imports.reset();
    module->functions.reset();
    module->tables.reset();
    module->memories.reset();
    module->globals.reset();
    module->tags.reset();
    module->exports.reset();
    module->elems.reset();
    module->elemItems.reset();
    module->datas.reset();
    module->codes.reset();
    module->code.reset();
    module->safepoints.reset();
    module->safepointSlots.reset();
    module->catchRanges.reset();
    module->catchClauses.reset();
    module->constOps.reset();
    module->customSections.reset();
}

const PrWasmFuncType* wasmModuleFunctionType(const WasmModule* module, uint32_t function) {
    return &wasmModuleType(module, module->functions.data[function])->function;
}

} // namespace pr_impl
