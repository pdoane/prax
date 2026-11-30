#include "pr/draw_fragment.h"
#include "pr/draw_fragment_reference.h"

int prTestDrawFragmentCApi(void);

// Tests that the public headers compile as C, with the options a caller fills in and the reference paths that a test
// names.
int prTestDrawFragmentCApi(void) {
    PrDrawFragmentOptions options = prDrawFragmentOptionsDefault();
    options.paths = PrDrawFragmentPaths_Strips;
    PrDrawFragmentReferenceFlags flags = PrDrawFragmentReferenceFlag_WalkEmbeds | PrDrawFragmentReferenceFlag_OwnLayers;
    PrStatus (*create)(PrGpuDevice*, const PrDrawFragmentOptions*, PrDrawRenderer**) = prDrawFragmentCreate;
    void (*reference)(PrDrawRenderer*, PrDrawFragmentReferenceFlags) = prDrawFragmentSetReference;
    return create == NULL || reference == NULL || flags == 0 || options.atlasSize < kPrDrawFragmentAtlasMinSize;
}
