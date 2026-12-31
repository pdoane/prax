// A view for another toolkit's application to embed: a counter that lib/ui builds, and lib/draw and lib/gpu draw. It
// uses no backend of lib/app. The host owns the window, the run loop and the input, and gives the view what it needs of
// each: the surface to present to, a size, and pointer events.
//
// A view is used from one thread, the one that its host's interface runs on.

#pragma once

#include "pr/app_event.h"
#include "pr/base.h"
#include "pr/surface.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The view.
typedef struct EmbedView EmbedView;

// Called when the view needs a frame that its host has not been asked for, from any thread.
typedef void (*EmbedViewWakeFn)(void* PR_NULLABLE context);

// Creates a view. `wake` must be callable until the view is destroyed.
EmbedView* embedViewCreate(EmbedViewWakeFn wake, void* PR_NULLABLE context);

// Destroys the view. The surface that it last presented to must still be valid.
void embedViewDestroy(EmbedView* PR_NULLABLE view);

// Adds the font file of `size` bytes at `bytes`, which the view copies, to what its text falls back to. A host adds one
// where the system gives an application no fonts, as a browser gives a page none.
void embedViewAddFont(EmbedView* view, const void* bytes, size_t size);

// Draws a frame of `extent` logical pixels, at `pixelRatio` device pixels to each, and presents it to `surface`.
// Returns true if the view wants another frame at the display's next refresh.
bool embedViewFrame(EmbedView* view, PrSurface surface, PrVec2 extent, float pixelRatio);

// Stops presenting to the surface, which the host is about to destroy or take away. The next frame presents again.
void embedViewReleaseSurface(EmbedView* view);

// Gives the view a pointer event of `kind`, at `position` in logical pixels from its top left. `id` is the pointer's
// among those that are down. The host draws a frame afterward.
void embedViewPointer(EmbedView* view, PrAppEventKind kind, PrAppPointerType type, uint32_t id, PrVec2 position);

// The count that the view shows, which its button raises and its host may read and set.
uint32_t embedViewCount(const EmbedView* view);
void embedViewSetCount(EmbedView* view, uint32_t count);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
