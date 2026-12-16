#include "pr/js.h"
#include "pr/js_class.h"

int prTestJsCApi(void);

// The public header compiled as C. An object that a root holds keeps its property through a collection.
int prTestJsCApi(void) {
    PrClock* clock = prClockManualCreate(0, (PrTimeSystem){0});
    PrJsHeap* heap = prJsHeapCreate(clock);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* object = prJsObjectCreate(heap);
    prJsObjectDefine(heap, object, PR_SV("x"), prJsNumber(3), PrJsAttribute_All);
    PrJsRoot* root = prJsRootCreate(heap, prJsObjectValue(object));
    prJsScopeEnd(heap, scope);
    prJsHeapCollect(heap);
    int result = prJsValueNumber(prJsObjectOwnProperty(heap, object, PR_SV("x"))) != 3;
    prJsRootDestroy(root);
    prJsHeapCollect(heap);
    result |= prJsHeapStats(heap).objects != 0;
    prJsHeapDestroy(heap);
    prClockDestroy(clock);
    return result;
}
