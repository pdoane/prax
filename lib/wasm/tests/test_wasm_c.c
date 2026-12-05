#include "pr/wasm.h"

int prTestWasmCApi(void);

// The public header compiled as C. A module that exports a function returning 7 compiles, instantiates and runs.
int prTestWasmCApi(void) {
    static const uint8_t bytes[] = {
        0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
        0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7f,
        0x03, 0x02, 0x01, 0x00,
        0x07, 0x05, 0x01, 0x01, 'f', 0x00, 0x00,
        0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x07, 0x0b,
    };
    const PrWasmModule* module = NULL;
    PrByteView view = {bytes, sizeof(bytes)};
    PrWasmEngine* engine = prWasmEngineCreate();
    if (prWasmModuleCreate(engine, view, &module, NULL) != PrStatus_Ok || module == NULL) {
        prWasmEngineRelease(engine);
        return 1;
    }
    PrWasmStore* store = prWasmStoreCreate(engine, NULL);
    PrWasmInstance* instance = NULL;
    int result = prWasmInstanceCreate(store, module, NULL, 0, &instance, NULL) != PrStatus_Ok;
    if (instance != NULL) {
        PrWasmExtern exported = prWasmInstanceExport(instance, 0);
        PrWasmValue value = {0};
        result |= prWasmFunctionCall(store, exported.function, &value) != PrWasmTrap_None;
        result |= value.int32 != 7;
    }
    prWasmStoreDestroy(store);
    prWasmModuleRelease(module);
    prWasmEngineRelease(engine);
    return result;
}
