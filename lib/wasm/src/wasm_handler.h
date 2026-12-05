// The interpreter's handlers, which wasm_handler.c defines, and the generated wasm_simd.c for the vector instructions:
// their form, the macros that a handler continues, traps and reads its operands with, and the operations on values that
// handlers share.

#pragma once

#include "pr/float.h"
#include "pr/integer.h"
#include "pr/mem.h"

#include "wasm/src/wasm_exec.h"

PR_ASSUME_NONNULL_BEGIN

// ---------------------------------------------------------------------------------------------------------------------
// Values

// The float that a slot holds, and the slot of a float, by its bits.
static inline float wasmF32Of(uint64_t slot) {
    uint32_t bits = (uint32_t)slot;
    float value;
    prMemCopy(&value, &bits, sizeof(value));
    return value;
}
static inline uint64_t wasmF32Slot(float value) {
    uint32_t bits;
    prMemCopy(&bits, &value, sizeof(bits));
    return bits;
}

// The double that a slot holds, and the slot of a double, by its bits.
static inline double wasmF64Of(uint64_t slot) {
    double value;
    prMemCopy(&value, &slot, sizeof(value));
    return value;
}
static inline uint64_t wasmF64Slot(double value) {
    uint64_t bits;
    prMemCopy(&bits, &value, sizeof(bits));
    return bits;
}

// The bits that are set.
static inline uint32_t wasmPopcount64(uint64_t x) {
    x = x - ((x >> 1) & 0x5555555555555555ull);
    x = (x & 0x3333333333333333ull) + ((x >> 2) & 0x3333333333333333ull);
    x = (x + (x >> 4)) & 0x0f0f0f0f0f0f0f0full;
    return (uint32_t)((x * 0x0101010101010101ull) >> 56);
}

// The zero bits above the highest set bit and below the lowest, which are all of them for zero.
static inline uint32_t wasmClz32(uint32_t x) {
    return x == 0 ? 32 : 31 - prU64HighestBit(x);
}
static inline uint32_t wasmCtz32(uint32_t x) {
    return x == 0 ? 32 : prU64LowestBit(x);
}
static inline uint64_t wasmClz64(uint64_t x) {
    return x == 0 ? 64 : 63 - prU64HighestBit(x);
}
static inline uint64_t wasmCtz64(uint64_t x) {
    return x == 0 ? 64 : prU64LowestBit(x);
}

// Rotates left and right, by the count modulo the width.
static inline uint32_t wasmRotl32(uint32_t x, uint32_t n) {
    n &= 31;
    return (x << n) | (x >> ((32 - n) & 31));
}
static inline uint32_t wasmRotr32(uint32_t x, uint32_t n) {
    n &= 31;
    return (x >> n) | (x << ((32 - n) & 31));
}
static inline uint64_t wasmRotl64(uint64_t x, uint64_t n) {
    n &= 63;
    return (x << n) | (x >> ((64 - n) & 63));
}
static inline uint64_t wasmRotr64(uint64_t x, uint64_t n) {
    n &= 63;
    return (x >> n) | (x << ((64 - n) & 63));
}

// The sign bit of each width, which abs, neg and copysign change alone, so that a NaN keeps its payload.
#define WASM_F32_SIGN 0x80000000ull
#define WASM_F64_SIGN 0x8000000000000000ull

// Rounds to the nearest integer, ties to even. Adding and subtracting 2^23 (2^52 for a double) rounds a smaller
// magnitude in the default rounding mode, and a larger one is already an integer.
static inline float wasmNearestF32(float x) {
    if (x != x)
        return x + x;
    float magnitude = prF32Abs(x);
    if (!(magnitude < 8388608.0f))
        return x;
    float rounded = (magnitude + 8388608.0f) - 8388608.0f;
    return wasmF32Of((wasmF32Slot(rounded) & ~WASM_F32_SIGN) | (wasmF32Slot(x) & WASM_F32_SIGN));
}
static inline double wasmNearestF64(double x) {
    if (x != x)
        return x + x;
    double magnitude = prF64Abs(x);
    if (!(magnitude < 4503599627370496.0))
        return x;
    double rounded = (magnitude + 4503599627370496.0) - 4503599627370496.0;
    return wasmF64Of((wasmF64Slot(rounded) & ~WASM_F64_SIGN) | (wasmF64Slot(x) & WASM_F64_SIGN));
}

// Rounds a float through a double, which holds it exactly, so the result is the float's own rounding.
static inline float wasmCeilF32(float x) {
    return (float)prF64Ceil((double)x);
}
static inline float wasmFloorF32(float x) {
    return (float)prF64Floor((double)x);
}
static inline float wasmTruncF32(float x) {
    return (float)prF64Trunc((double)x);
}

// The minimum and maximum of WebAssembly, which propagate NaN and order -0 below +0.
static inline float wasmMinF32(float x, float y) {
    if (x != x || y != y)
        return x + y;
    if (x == y)
        return wasmF32Of(wasmF32Slot(x) | wasmF32Slot(y));
    return x < y ? x : y;
}
static inline float wasmMaxF32(float x, float y) {
    if (x != x || y != y)
        return x + y;
    if (x == y)
        return wasmF32Of(wasmF32Slot(x) & wasmF32Slot(y));
    return x > y ? x : y;
}
static inline double wasmMinF64(double x, double y) {
    if (x != x || y != y)
        return x + y;
    if (x == y)
        return wasmF64Of(wasmF64Slot(x) | wasmF64Slot(y));
    return x < y ? x : y;
}
static inline double wasmMaxF64(double x, double y) {
    if (x != x || y != y)
        return x + y;
    if (x == y)
        return wasmF64Of(wasmF64Slot(x) & wasmF64Slot(y));
    return x > y ? x : y;
}

// ---------------------------------------------------------------------------------------------------------------------
// Handlers

// A handler (WasmHandler), named by its instruction.
#define WASM_HANDLER(name)                                                                                \
    const WasmOp* PR_NULLABLE PR_PRESERVE_NONE wasmOp##name(const WasmOp* ip, uint64_t* fp, WasmThread* thread, \
        uint8_t* PR_NULLABLE memory)

// The handler of each instruction, which wasm_handler.c defines, or wasm_simd.c for a vector instruction.
#define WASM_HANDLER_DECLARATION(name) WASM_HANDLER(name);
WASM_OPS(WASM_HANDLER_DECLARATION)
#undef WASM_HANDLER_DECLARATION

// Continues at `next`.
#if WASM_TAIL_CALLS
#define DISPATCH(next)                                                \
    do {                                                              \
        const WasmOp* next_ = (next);                                 \
        PR_MUSTTAIL return next_->handler(next_, fp, thread, memory); \
    } while (0)
#else
#define DISPATCH(next)           \
    do {                         \
        thread->fp = fp;         \
        thread->memory = memory; \
        return (next);           \
    } while (0)
#endif

// Continues at the next instruction, or ends the call with a trap.
#define NEXT() DISPATCH(ip + 1)
#define TRAP(trap) return wasmTrapped(thread, PrWasmTrap_##trap)

// An instruction's 64-bit immediate, and the values of slots.
#define IMM(op) ((uint64_t)(op)->c | ((uint64_t)(op)->d << 32))
#define U32(slot) ((uint32_t)fp[slot])
#define S32(slot) ((int32_t)(uint32_t)fp[slot])
#define S64(slot) ((int64_t)fp[slot])

// Ends the call that the thread runs with `trap`.
static inline const WasmOp* PR_NULLABLE wasmTrapped(WasmThread* thread, PrWasmTrap trap) {
    thread->trap = trap;
    return NULL;
}

// The current instance, which a running function always has.
static inline WasmInstanceData* wasmInstanceOf(const WasmThread* thread) {
    return (WasmInstanceData*)thread->instance;
}

// Reloads the memory of the current instance, which another call or a growth may have moved or grown.
#define RELOAD_MEMORY()                                           \
    do {                                                          \
        WasmMemory* memory_ = wasmInstanceOf(thread)->memory;     \
        memory = memory_->data;                                   \
        thread->memorySize = memory_->size;                       \
    } while (0)

PR_ASSUME_NONNULL_END
