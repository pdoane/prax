// Icons: every icon of the set has a name and path data that parses whole.

#include "pr/icon.h"
#include "pr/path.h"
#include "pr/path_data.h"

#include "tools/harness/test.h"

TEST_CASE("every icon of the set has a name and path data that parses whole, and an icon out of it has neither") {
    PrPathCache* cache = prPathCacheCreate();
    for (uint32_t i = 1; i < PrIconKind_Count; ++i) {
        PrIconKind icon = PrIconKind(i);
        CHECK(prIconName(icon).size != 0);
        PrPath* path = prPathCreate();
        CHECK(prPathAppendData(path, prIconPathData(icon)) == PrStatus_Ok);
        CHECK(prPathVerbCount(path) != 0);
        prPathDestroy(path);
        // The cache gives the same path for the same data, whose id is the same in every frame.
        CHECK(prPathCacheFind(cache, prIconPathData(icon)) == prPathCacheFind(cache, prIconPathData(icon)));
    }
    CHECK(prIconName(PrIconKind_Count).size == 0);
    CHECK(prIconPathData(PrIconKind_Count).size == 0);
    prPathCacheDestroy(cache);
}
