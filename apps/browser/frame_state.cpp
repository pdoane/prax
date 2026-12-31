// The state that a frame of the browser's window draws, and whether a frame would show what the window already shows.

#include "apps/browser/frame_state.h"

namespace browser {

bool frameShowsSame(const FrameState* PR_NULLABLE shown, const FrameState& next, FrameChangeFlags changes) {
    if (shown == nullptr || changes != 0 || (shown->occluded && !next.occluded))
        return false;
    // The zoom matters only to a page that shows.
    bool page = shown->compositor == next.compositor && shown->showsPage == next.showsPage &&
        shown->pageOrigin.x == next.pageOrigin.x && shown->pageOrigin.y == next.pageOrigin.y &&
        shown->pageExtent.x == next.pageExtent.x && shown->pageExtent.y == next.pageExtent.y &&
        (!next.showsPage || shown->zoom == next.zoom);
    return page && shown->extent.x == next.extent.x && shown->extent.y == next.extent.y &&
        shown->display == next.display && shown->preferences == next.preferences && shown->pointers == next.pointers &&
        shown->textureGeneration == next.textureGeneration;
}

} // namespace browser
