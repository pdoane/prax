// Forma's carousel: slides shown one at a time, or a few, in a strip that buttons, the keys and a drag move along.

#pragma once

#include "pr/forma.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A carousel: its key, how many slides it has, the first slide that it shows, which the carousel reads and writes in
// the call that creates it, how many slides it shows at once, 1 for 0, its name, whether its slides go top to bottom
// rather than along the line, whether it goes on from the last slide to the first and back, and whether it shows a dot
// for each place that it stops at.
typedef struct PrFormaCarousel {
    PrUiKey key;
    uint32_t count;
    uint32_t* index;
    uint32_t perView;
    PrStringView name;
    bool vertical;
    bool loop;
    bool dots;
} PrFormaCarousel;

// Creates a carousel that fills the width of `parent`, and its height too if its slides go top to bottom, and returns
// it. Its slides slide into view: the buttons either side of it and the arrows along its axis, which reach it from what
// has focus inside it, move by a slide, toward the end in the direction of the text, and a drag moves the strip with
// the pointer and settles on the nearest slide, or the next one, past a short throw or at a flick. A dot shows the
// slide that it stops at. The buttons at either end are disabled, unless it loops.
PrLayoutNode prFormaCarousel(PrUiBuilder* builder, PrLayoutNode parent, PrFormaCarousel carousel);

// Returns the slide at `index` of `carousel`, a carousel that prFormaCarousel returned in the current round, where the
// caller creates the slide's content.
PrLayoutNode prFormaCarouselSlide(PrUiBuilder* builder, PrLayoutNode carousel, uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
